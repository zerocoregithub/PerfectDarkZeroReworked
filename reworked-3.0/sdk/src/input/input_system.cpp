/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>

#include <rex/dbg.h>
#include <rex/input/button_icons.h>
#include <rex/input/deadzone.h>
#include <rex/input/device_assignment.h>
#include <rex/input/flags.h>
#include <rex/input/input_driver.h>
#include <rex/input/input_system.h>
#include <rex/input/mnk/mnk_input_driver.h>
#include <rex/input/nop/nop_input_driver.h>
#include <rex/input/sdl/sdl_input_driver.h>
#include <rex/input/state_merge.h>
#include <rex/input/xinput/xinput_input_driver.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>

REXCVAR_DEFINE_STRING(input_backend, "sdl", "Input", "Input backend: sdl, xinput")
    .allowed({"sdl", "xinput"});

REXCVAR_DEFINE_BOOL(guide_button, false, "Input", "Enable guide button pass-through");

REXCVAR_DEFINE_BOOL(vibration, true, "Input", "Enable controller vibration");
REXCVAR_DEFINE_INT32(vibration_intensity, 100, "Input", "Controller vibration intensity percent")
    .range(0, 100);

REXCVAR_DEFINE_DOUBLE(left_stick_deadzone_percentage, 0.0, "Input",
                      "Deadzone applied to the left stick, as a fraction of its range")
    .range(0.0, 1.0);
REXCVAR_DEFINE_DOUBLE(right_stick_deadzone_percentage, 0.0, "Input",
                      "Deadzone applied to the right stick, as a fraction of its range")
    .range(0.0, 1.0);
namespace rex::input {

namespace {

// Synthetic devices are parked past every physical ordinal so they cannot push
// a real pad off guest user 0. SlotAssignment routes them by their synthetic
// flag and never reads this value.
constexpr uint32_t kSyntheticOrdinal = UINT32_MAX;

// XN_SYS_INPUTDEVICESCHANGED
constexpr uint32_t kXNotificationSystemInputDevicesChanged = 0x00000012;

}  // namespace

InputSystem::InputSystem(rex::ui::Window* window) : window_(window) {}

InputSystem::~InputSystem() = default;

X_STATUS InputSystem::Setup() {
  return X_STATUS_SUCCESS;
}

void InputSystem::Shutdown() {
  std::lock_guard lock(devices_mutex_);
  // device_owners_ holds raw driver pointers.
  devices_.clear();
  device_owners_.clear();
  drivers_.clear();
}

void InputSystem::StopVibrationForExit() {
  exiting_.store(true, std::memory_order_release);
  // A straggling guest can hold the input lock indefinitely during shutdown.
  std::unique_lock lock(devices_mutex_, std::defer_lock);
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
  while (!lock.try_lock()) {
    if (std::chrono::steady_clock::now() >= deadline) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  for (auto& driver : drivers_) {
    driver->StopVibrationForExit();
  }
}

void InputSystem::AddDriver(std::unique_ptr<InputDriver> driver) {
  drivers_.push_back(std::move(driver));
}

void InputSystem::AttachWindow(rex::ui::Window* window) {
  window_ = window;
  for (auto& driver : drivers_) {
    driver->OnWindowAvailable(window);
  }
}

void InputSystem::SetActiveCallback(std::function<bool()> callback) {
  std::lock_guard lock(devices_mutex_);
  active_callback_=callback;
  for (auto& driver : drivers_) {
    driver->set_is_active_callback(callback);
  }
}

void InputSystem::SetDeviceAssignment(std::unique_ptr<DeviceAssignment> assignment) {
  std::lock_guard lock(devices_mutex_);
  assignment_ = std::move(assignment);
  if (assignment_) {
    assignment_->OnDevicesChanged(devices_);
  }
}

void InputSystem::RefreshDevices() {
  std::vector<DeviceInfo> seen;
  std::vector<InputDriver*> owners;
  std::vector<DeviceInfo> enumerated;
  for (auto& driver : drivers_) {
    enumerated.clear();
    driver->EnumerateDevices(enumerated);
    for (auto& info : enumerated) {
      seen.push_back(std::move(info));
      owners.push_back(driver.get());
    }
  }

  // The drivers were polled, but most calls see the very same devices. Keep
  // the list (and its ordinals) when the rebuild below would produce it again:
  // the same ids from the same drivers with the same metadata. devices_ is
  // sorted by ordinal, physical devices first, so they match by id whatever
  // order the drivers enumerate them in (a replugged pad enumerates before an
  // older one); the synthetic ones share one ordinal and keep their enumeration
  // order, which decides GetCapabilities, so that order must match too.
  const auto same_devices = [&] {
    if (seen.size() != devices_.size()) {
      return false;
    }
    const size_t physical_count = size_t(std::count_if(
        devices_.begin(), devices_.end(), [](const DeviceInfo& d) { return !d.synthetic; }));
    size_t synthetic_seen = 0;
    // Each known device answers one enumerated one (ids could repeat).
    uint64_t matched = 0;
    if (devices_.size() > 64) {
      return false;
    }
    for (size_t i = 0; i < seen.size(); i++) {
      size_t j = 0;
      while (j < devices_.size() && devices_[j].id != seen[i].id) {
        j++;
      }
      if (j == devices_.size() || (matched >> j & 1) || device_owners_[j] != owners[i]) {
        return false;
      }
      matched |= uint64_t(1) << j;
      const DeviceInfo& known = devices_[j];
      if (known.name != seen[i].name || known.guid != seen[i].guid ||
          known.subtype != seen[i].subtype || known.synthetic != seen[i].synthetic) {
        return false;
      }
      if (seen[i].synthetic && j != physical_count + synthetic_seen++) {
        return false;
      }
    }
    return true;
  };
  if (same_devices()) {
    return;
  }

  // Carry forward ordinals already handed out, so a device keeps its guest user
  // when another pad is unplugged.
  bool changed = seen.size() != devices_.size();
  std::vector<bool> fresh(seen.size(), false);
  for (size_t i = 0; i < seen.size(); i++) {
    auto existing = std::find_if(devices_.begin(), devices_.end(),
                                 [&](const DeviceInfo& d) { return d.id == seen[i].id; });
    if (existing != devices_.end()) {
      seen[i].ordinal = existing->ordinal;
      continue;
    }
    fresh[i] = true;
    changed = true;
  }

  // Runs after the carry-forward pass so a new device cannot take an ordinal a
  // live one is still holding. Lowest free rather than a growing counter,
  // because a reconnected pad arrives as a new device and would otherwise walk
  // off the end of the guest users.
  for (size_t i = 0; i < seen.size(); i++) {
    if (!fresh[i]) {
      continue;
    }
    // Only physical devices consume an ordinal, so the first pad to connect is
    // guest user 0 however many synthetic devices enumerated ahead of it.
    if (seen[i].synthetic) {
      seen[i].ordinal = kSyntheticOrdinal;
      fresh[i] = false;
      continue;
    }
    auto taken = [&](uint32_t candidate) {
      for (size_t j = 0; j < seen.size(); j++) {
        if (!fresh[j] && !seen[j].synthetic && seen[j].ordinal == candidate) {
          return true;
        }
      }
      return false;
    };
    uint32_t ordinal = 0;
    while (taken(ordinal)) {
      ordinal++;
    }
    seen[i].ordinal = ordinal;
    fresh[i] = false;
  }

  for (const auto& old : devices_) {
    if (std::none_of(seen.begin(), seen.end(),
                     [&](const DeviceInfo& d) { return d.id == old.id; })) {
      active_devices_.Forget(old.id);
      changed = true;
    }
  }

  std::vector<size_t> order(seen.size());
  for (size_t i = 0; i < order.size(); i++) {
    order[i] = i;
  }
  // Stable: synthetic devices share one ordinal, and their relative order
  // decides which answers GetCapabilities when no pad is attached.
  std::stable_sort(order.begin(), order.end(),
                   [&](size_t a, size_t b) { return seen[a].ordinal < seen[b].ordinal; });

  devices_.clear();
  device_owners_.clear();
  for (size_t i : order) {
    devices_.push_back(std::move(seen[i]));
    device_owners_.push_back(owners[i]);
  }

  if (changed && assignment_) {
    assignment_->OnDevicesChanged(devices_);
  }
}

InputDriver* InputSystem::DriverForDevice(DeviceId id) {
  for (size_t i = 0; i < devices_.size(); i++) {
    if (devices_[i].id == id) {
      return device_owners_[i];
    }
  }
  return nullptr;
}

bool InputSystem::GetDeviceMotion(DeviceId id, MotionSample& out) {
  std::lock_guard lock(devices_mutex_);
  out = {};
  auto* driver = DriverForDevice(id);
  return driver && driver->GetDeviceMotion(id, out);
}
void InputSystem::GetDeviceMotionSamples(DeviceId id,uint64_t after,std::vector<MotionSample>& out) {
  std::lock_guard lock(devices_mutex_);
  out.clear();
  if (auto* driver=DriverForDevice(id)) driver->GetDeviceMotionSamples(id,after,out);
}
uint64_t InputSystem::GetDeviceExtraButtons(DeviceId id) {
  std::lock_guard lock(devices_mutex_);
  auto* driver=DriverForDevice(id);
  return driver?driver->GetDeviceExtraButtons(id):0;
}
NativeInputCapabilities InputSystem::GetDeviceNativeCapabilities(DeviceId id) {
  std::lock_guard lock(devices_mutex_);
  auto* driver=DriverForDevice(id);
  return driver?driver->GetDeviceNativeCapabilities(id):NativeInputCapabilities{};
}

const DeviceInfo* InputSystem::DeviceInfoFor(DeviceId id) const {
  for (const auto& device : devices_) {
    if (device.id == id) {
      return &device;
    }
  }
  return nullptr;
}

DeviceId InputSystem::ChooseDeviceForUser(uint32_t user_index) const {
  if (!assignment_) {
    return DeviceId::kInvalid;
  }
  std::vector<DeviceId> ids;
  assignment_->DevicesForUser(user_index, ids);
  if (ids.empty()) {
    return DeviceId::kInvalid;
  }
  // Prefer the pad in hand, so button glyphs follow it rather than whichever
  // device enumerated first.
  DeviceId chosen = active_devices_.Active(user_index);
  if (std::find(ids.begin(), ids.end(), chosen) == ids.end()) {
    chosen = ids.front();
  }
  return chosen;
}

X_RESULT InputSystem::GetCapabilities(uint32_t user_index, uint32_t flags,
                                      X_INPUT_CAPABILITIES* out_caps) {
  SCOPE_profile_cpu_f("hid");
  std::lock_guard lock(devices_mutex_);
  if (!out_caps || !assignment_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  RefreshDevices();
  DeviceId chosen = ChooseDeviceForUser(user_index);
  auto* driver = DriverForDevice(chosen);
  if (!driver) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  return driver->GetDeviceCapabilities(chosen, flags, out_caps);
}

void InputSystem::UpdateConnectedUser(uint32_t user_index, bool connected) {
  if (user_index >= kMaxGuestUsers || connected_users_.test(user_index) == connected) {
    return;
  }
  connected_users_.set(user_index, connected);
  if (connected) {
    REXLOG_INFO("New controller connected to slot {}.", user_index);
  } else {
    REXLOG_INFO("Controller disconnected from slot {}.", user_index);
  }

  // Titles poll capabilities off this rather than every frame, so without it
  // a pad plugged in mid-game is never noticed.
  if (auto* kernel_state = REX_KERNEL_STATE()) {
    kernel_state->BroadcastNotification(kXNotificationSystemInputDevicesChanged, 0);
  }

  if (!connected) {
    consumed_buttons_[user_index] = 0;
  }
}

X_RESULT InputSystem::GetState(uint32_t user_index, X_INPUT_STATE* out_state) {
  SCOPE_profile_cpu_f("hid");
  std::lock_guard lock(devices_mutex_);

  // A dialog owns the controller: the title sees it idle, but still learns
  // which users have one (canary `96ce1ac47`, title 58410A24).
  if (ui_input_blockers_.load() > 0) {
    X_INPUT_STATE discarded = {};
    const X_RESULT connected = GetStateLocked(user_index, &discarded);
    if (out_state) {
      std::memset(out_state, 0, sizeof(*out_state));
    }
    return connected;
  }

  X_RESULT result = GetStateLocked(user_index, out_state);

  if (result == X_ERROR_SUCCESS && out_state && user_index < kMaxGuestUsers &&
      consumed_buttons_[user_index] != 0) {
    const uint16_t buttons = out_state->gamepad.buttons;
    // Each button leaves the mask once the player lets go of it.
    consumed_buttons_[user_index] &= buttons;
    out_state->gamepad.buttons = static_cast<uint16_t>(buttons & ~consumed_buttons_[user_index]);
  }

  return result;
}

X_RESULT InputSystem::GetStateForUI(uint32_t user_index, X_INPUT_STATE* out_state) {
  SCOPE_profile_cpu_f("hid");
  std::lock_guard lock(devices_mutex_);
  return GetStateLocked(user_index, out_state, true);
}

X_RESULT InputSystem::GetPadStateForUI(X_INPUT_STATE* out_state) {
  std::lock_guard lock(devices_mutex_);
  RefreshDevices();
  X_INPUT_STATE merged = {};
  bool any = false;
  for (size_t i = 0; i < devices_.size(); i++) {
    X_INPUT_STATE state = {};
    if (devices_[i].synthetic ||
        device_owners_[i]->GetDeviceStateForUI(devices_[i].id, &state) != X_ERROR_SUCCESS) {
      continue;
    }
    if (any) {
      MergeInto(merged, state);
    } else {
      merged = state;
      any = true;
    }
  }
  if (!any) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  merged.gamepad.buttons = CancelOppositeDpadDirections(merged.gamepad.buttons);
  *out_state = merged;
  return X_ERROR_SUCCESS;
}

X_RESULT InputSystem::GetStateLocked(uint32_t user_index, X_INPUT_STATE* out_state, bool for_ui) {
  if (!assignment_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  RefreshDevices();
  std::vector<DeviceId> ids;
  assignment_->DevicesForUser(user_index, ids);


  X_INPUT_STATE merged = {};
  bool any = false;
  DeviceId icon_device_in_use = DeviceId::kInvalid;
  DeviceId other_in_use = DeviceId::kInvalid;
  for (DeviceId id : ids) {
    auto* driver = DriverForDevice(id);
    if (!driver) {
      continue;
    }
    X_INPUT_STATE state = {};
    const X_RESULT result = for_ui ? driver->GetDeviceStateForUI(id, &state)
                                  : driver->GetDeviceState(id, &state);
    if (result != X_ERROR_SUCCESS) {
      continue;
    }
    active_devices_.Observe(user_index, id, state.gamepad);
    if (!IsNeutral(state.gamepad)) {
      (id == icon_device_ ? icon_device_in_use : other_in_use) = id;
    }
    if (!for_ui && device_filter_) {
      if (const auto* info=DeviceInfoFor(id)) device_filter_(user_index,*info,state);
    }
    if (!any) {
      merged = state;
      any = true;
    } else {
      MergeInto(merged, state);
    }
  }

  if (!any) {
    UpdateConnectedUser(user_index, false);
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  UpdateConnectedUser(user_index, true);
  // The button icons follow the first player's hands (one set for the screen),
  // and stay with a device while it's in use: a held stick and a moving mouse
  // would otherwise have the icons made again on every poll.
  if (user_index == 0 && icon_device_in_use == DeviceId::kInvalid &&
      other_in_use != DeviceId::kInvalid) {
    icon_device_ = other_in_use;
    if (const DeviceInfo* device = DeviceInfoFor(icon_device_)) {
      NoteButtonIconDevice(device->synthetic     ? ButtonIconSet::kKeyboard
                           : device->playstation ? ButtonIconSet::kPlayStation
                                                 : ButtonIconSet::kOriginal);
    }
  }
  merged.gamepad.buttons = CancelOppositeDpadDirections(merged.gamepad.buttons);
  AdjustDeadzoneLevels(user_index, &merged.gamepad);
  if (static_cast<uint16_t>(merged.gamepad.buttons) != 0 && user_index < kMaxGuestUsers) {
    last_used_user_ = user_index;
  }
  if (out_state) {
    *out_state = merged;
  }
  return X_ERROR_SUCCESS;
}

void InputSystem::AddUIInputBlocker() {
  std::lock_guard lock(devices_mutex_);
  if (ui_input_blockers_.fetch_add(1) == 0) {
    for (auto& driver : drivers_) {
      driver->DiscardPendingState();
    }
  }
}

void InputSystem::RemoveUIInputBlocker() {
  // Whatever is held right now stays masked until released, so the press that
  // dismissed the dialog is not also read as a press in the game.
  std::lock_guard lock(devices_mutex_);
  for (auto& driver : drivers_) {
    driver->DiscardPendingState();
  }
  X_INPUT_STATE state = {};
  for (uint32_t user_index = 0; user_index < kMaxGuestUsers; user_index++) {
    if (GetStateLocked(user_index, &state, true) == X_ERROR_SUCCESS) {
      consumed_buttons_[user_index] |= static_cast<uint16_t>(state.gamepad.buttons);
    }
  }

  // Discarded before unblocking so the title gets no keystrokes made in the UI.
  for (auto& driver : drivers_) {
    driver->DiscardPendingState();
    driver->DiscardKeystrokes();
  }
  ui_input_blockers_.fetch_sub(1);
}

bool InputSystem::GetVibrationEnabled() const {
  return REXCVAR_GET(vibration);
}

void InputSystem::ToggleVibration() {
  REXCVAR_SET(vibration, !REXCVAR_GET(vibration));
  // The guest's next SetState may never come while a motor is running.
  X_INPUT_VIBRATION silence = {};
  for (uint32_t user_index = 0; user_index < kMaxGuestUsers; user_index++) {
    SetState(user_index, &silence);
  }
}

void InputSystem::AdjustDeadzoneLevels(uint32_t user_index, X_INPUT_GAMEPAD* gamepad) const {
  if (user_index >= kMaxGuestUsers || !gamepad) {
    return;
  }

  // Radial, of the thumbstick range (see ApplyRadialDeadzone).
  auto apply = ApplyRadialDeadzone;
  int16_t lx = gamepad->thumb_lx;
  int16_t ly = gamepad->thumb_ly;
  apply(REXCVAR_GET(left_stick_deadzone_percentage), lx, ly);
  gamepad->thumb_lx = lx;
  gamepad->thumb_ly = ly;

  int16_t rx = gamepad->thumb_rx;
  int16_t ry = gamepad->thumb_ry;
  apply(REXCVAR_GET(right_stick_deadzone_percentage), rx, ry);
  gamepad->thumb_rx = rx;
  gamepad->thumb_ry = ry;
}

X_INPUT_VIBRATION InputSystem::ModifyVibrationLevel(const X_INPUT_VIBRATION* vibration) const {
  X_INPUT_VIBRATION modified = *vibration;
  if (!REXCVAR_GET(vibration)) {
    modified.left_motor_speed = 0;
    modified.right_motor_speed = 0;
  } else {
    const uint32_t percent=uint32_t(std::clamp(REXCVAR_GET(vibration_intensity),0,100));
    modified.left_motor_speed=uint16_t(uint32_t(modified.left_motor_speed)*percent/100);
    modified.right_motor_speed=uint16_t(uint32_t(modified.right_motor_speed)*percent/100);
  }
  return modified;
}

X_RESULT InputSystem::SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration) {
  if (exiting_.load(std::memory_order_acquire)) {
    return X_ERROR_SUCCESS;
  }
  SCOPE_profile_cpu_f("hid");
  std::lock_guard lock(devices_mutex_);
  if (exiting_.load(std::memory_order_acquire)) {
    return X_ERROR_SUCCESS;
  }
  if (!assignment_ || !vibration) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  RefreshDevices();
  std::vector<DeviceId> ids;
  assignment_->DevicesForUser(user_index, ids);

  const X_INPUT_VIBRATION modified = ModifyVibrationLevel(vibration);

  // Every pad on this user belongs to the same player, so all of them buzz.
  // Only pads decide the result: synthetic devices accept any vibration and
  // would otherwise report success for a pad that never rumbled.
  bool any_pad = false;
  bool any_synthetic = false;
  bool pad_rumbled = false;
  X_RESULT pad_error = X_ERROR_DEVICE_NOT_CONNECTED;
  for (DeviceId id : ids) {
    auto* driver = DriverForDevice(id);
    const DeviceInfo* info = DeviceInfoFor(id);
    if (!driver || !info) {
      continue;
    }
    X_INPUT_VIBRATION per_device = modified;
    X_RESULT result = driver->SetDeviceVibration(id, &per_device);
    if (info->synthetic) {
      any_synthetic = true;
      continue;
    }
    any_pad = true;
    if (result == X_ERROR_SUCCESS) {
      pad_rumbled = true;
    } else {
      pad_error = result;
    }
  }
  if (any_pad) {
    return pad_rumbled ? X_ERROR_SUCCESS : pad_error;
  }
  return any_synthetic ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
}

X_RESULT InputSystem::GetKeystroke(uint32_t user_index, uint32_t flags,
                                   X_INPUT_KEYSTROKE* out_keystroke) {
  SCOPE_profile_cpu_f("hid");
  std::lock_guard lock(devices_mutex_);
  if (!assignment_) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  RefreshDevices();
  std::vector<DeviceId> ids;
  assignment_->DevicesForUser(user_index, ids);

  // A dialog owns the keyboard: what is typed there never reaches the title.
  // Releases of presses it already received still do.
  const bool ui_blocked = ui_input_blockers_.load() > 0;

  bool any_connected = false;
  for (DeviceId id : ids) {
    auto* driver = DriverForDevice(id);
    if (!driver) {
      continue;
    }
    if (ui_blocked) {
      driver->DiscardKeystrokes();
    }
    X_RESULT result = driver->GetDeviceKeystroke(id, flags, out_keystroke);
    if (result == X_ERROR_SUCCESS) {
      out_keystroke->user_index = static_cast<uint8_t>(user_index);
      return result;
    }
    if (result != X_ERROR_DEVICE_NOT_CONNECTED) {
      any_connected = true;
    }
  }
  return any_connected ? X_ERROR_EMPTY : X_ERROR_DEVICE_NOT_CONNECTED;
}

std::unique_ptr<InputSystem> CreateDefaultInputSystem(bool tool_mode) {
  auto input = std::make_unique<InputSystem>(nullptr);

  if (!tool_mode) {
#if REX_PLATFORM_WIN32
    if (REXCVAR_GET(input_backend) == "xinput") {
      auto xinput_driver = std::make_unique<xinput::XinputInputDriver>(nullptr, 0);
      if (xinput_driver->Setup() == X_STATUS_SUCCESS) {
        input->AddDriver(std::move(xinput_driver));
      }
    }
#endif

    if (REXCVAR_GET(input_backend) == "sdl") {
      auto sdl_driver = std::make_unique<sdl::SDLInputDriver>(nullptr, 0);
      if (sdl_driver->Setup() == X_STATUS_SUCCESS) {
        input->AddDriver(std::move(sdl_driver));
      }
    }

    // MnK driver (keyboard/mouse -> controller emulation)
    auto mnk_driver = std::make_unique<mnk::MnkInputDriver>(nullptr, 0);
    if (mnk_driver->Setup() == X_STATUS_SUCCESS) {
      input->AddDriver(std::move(mnk_driver));
    }
  }

  // NOP driver (primary in tool mode, fallback otherwise)
  uint8_t nop_index = tool_mode ? 0 : 1;
  input->AddDriver(std::make_unique<nop::NopInputDriver>(nullptr, nop_index));
  input->SetDeviceAssignment(std::make_unique<SlotAssignment>());
  return input;
}

}  // namespace rex::input
