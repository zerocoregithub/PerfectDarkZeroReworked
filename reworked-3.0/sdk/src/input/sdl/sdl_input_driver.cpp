/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <string_view>

#include <rex/assert.h>
#include <rex/chrono/clock.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/input/flags.h>
#include <rex/input/sdl/sdl_input_driver.h>
#include <unordered_set>
#include <rex/logging.h>
#include <rex/ui/virtual_key.h>

REXCVAR_DEFINE_INT32(pdz_rumble_strength, 100, "Input", "Motor strength in percent").range(0,100);
REXCVAR_DEFINE_STRING(hid_mappings_file, "gamecontrollerdb.txt", "Input",
                      "Path to SDL gamecontroller mappings file");

namespace rex::input::sdl {

namespace {

// SDL clamps to SDL_MAX_RUMBLE_DURATION_MS, which is not a public constant.
constexpr uint32_t kRumbleDurationMs = 0xFFFF;

bool NativeSteamRequested() {
  return rex::cvar::GetFlagInfo("pdz_gyro_steam_driver") &&
         rex::cvar::Query<bool>("pdz_gyro_steam_driver");
}

bool SteamVirtual(SDL_Gamepad* pad) {
  return SDL_GetGamepadSteamHandle(pad) != 0 ||
         (SDL_GetGamepadVendor(pad) == 0x28de &&
          SDL_GetGamepadProduct(pad) == 0x11ff);
}

// Steam's process-local SDL blacklist can hide the physical controller even
// when the user explicitly requests native input. Preserve every other pair,
// including Steam's virtual gamepad; never modify Steam's global settings.
void AllowNativeSteamDevices() {
  for (const char* key : {SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES,
                          SDL_HINT_HIDAPI_IGNORE_DEVICES}) {
    const char* value = SDL_GetHint(key);
    if (!value || !*value) continue;
    char* file = *value == '@' ? static_cast<char*>(SDL_LoadFile(value + 1, nullptr)) : nullptr;
    if (*value == '@' && !file) continue;
    const char* cursor = file ? file : value;
    std::string retained;
    bool changed = false;
    while ((cursor = SDL_strstr(cursor, "0x"))) {
      char* end = nullptr;
      const auto vendor = SDL_strtol(cursor, &end, 0);
      const char* product_start = SDL_strstr(end, "0x");
      if (!product_start) break;
      const auto product = SDL_strtol(product_start, &end, 0);
      if (vendor == 0x28de && product != 0x11ff) {
        changed = true;
      } else {
        if (!retained.empty()) retained += ',';
        retained.append(cursor, end - cursor);
      }
      cursor = end;
    }
    SDL_free(file);
    if (changed) {
      SDL_SetHintWithPriority(key, retained.c_str(), SDL_HINT_OVERRIDE);
      REXLOG_INFO("Native Steam input: removed physical Valve devices from {}", key);
    }
  }
}

const char* JoystickTypeName(SDL_JoystickType t) {
  switch (t) {
    case SDL_JOYSTICK_TYPE_UNKNOWN:
      return "Unknown";
    case SDL_JOYSTICK_TYPE_GAMEPAD:
      return "Gamepad";
    case SDL_JOYSTICK_TYPE_WHEEL:
      return "Wheel";
    case SDL_JOYSTICK_TYPE_ARCADE_STICK:
      return "ArcadeStick";
    case SDL_JOYSTICK_TYPE_FLIGHT_STICK:
      return "FlightStick";
    case SDL_JOYSTICK_TYPE_DANCE_PAD:
      return "DancePad";
    case SDL_JOYSTICK_TYPE_GUITAR:
      return "Guitar";
    case SDL_JOYSTICK_TYPE_DRUM_KIT:
      return "DrumKit";
    case SDL_JOYSTICK_TYPE_ARCADE_PAD:
      return "ArcadePad";
    case SDL_JOYSTICK_TYPE_THROTTLE:
      return "Throttle";
    default:
      return "?";
  }
}

const char* XInputSubTypeName(uint8_t s) {
  switch (s) {
    case XINPUT_DEVSUBTYPE_GAMEPAD:
      return "GAMEPAD";
    case XINPUT_DEVSUBTYPE_WHEEL:
      return "WHEEL";
    case XINPUT_DEVSUBTYPE_ARCADE_STICK:
      return "ARCADE_STICK";
    case XINPUT_DEVSUBTYPE_FLIGHT_STICK:
      return "FLIGHT_STICK";
    case XINPUT_DEVSUBTYPE_DANCE_PAD:
      return "DANCE_PAD";
    case XINPUT_DEVSUBTYPE_GUITAR:
      return "GUITAR";
    case XINPUT_DEVSUBTYPE_GUITAR_ALTERNATE:
      return "GUITAR_ALTERNATE";
    case XINPUT_DEVSUBTYPE_DRUM_KIT:
      return "DRUM_KIT";
    case XINPUT_DEVSUBTYPE_GUITAR_BASS:
      return "GUITAR_BASS";
    case XINPUT_DEVSUBTYPE_ARCADE_PAD:
      return "ARCADE_PAD";
    default:
      return "?";
  }
}

// 'needle' must be lowercase ASCII.
bool NameContainsCI(const char* name, std::string_view needle) {
  if (!name || needle.empty()) {
    return false;
  }
  const std::string_view haystack(name);
  return std::search(
             haystack.begin(), haystack.end(), needle.begin(), needle.end(), [](char a, char b) {
               return std::tolower(static_cast<unsigned char>(a)) == static_cast<unsigned char>(b);
             }) != haystack.end();
}

// SDL_JoystickType numbering diverges from XINPUT_DEVSUBTYPE_* past value 6,
// so it cannot simply be cast.
uint8_t SdlTypeToXInputSubType(SDL_JoystickType t, const char* name) {
  switch (t) {
    case SDL_JOYSTICK_TYPE_GAMEPAD:
      // SDL's XInput backend bakes the SubType into the device name, e.g.
      // "XInput Guitar #1".
      if (NameContainsCI(name, "guitar")) {
        return XINPUT_DEVSUBTYPE_GUITAR;
      }
      if (NameContainsCI(name, "drum")) {
        return XINPUT_DEVSUBTYPE_DRUM_KIT;
      }
      if (NameContainsCI(name, "wheel")) {
        return XINPUT_DEVSUBTYPE_WHEEL;
      }
      if (NameContainsCI(name, "dancepad") || NameContainsCI(name, "dance pad")) {
        return XINPUT_DEVSUBTYPE_DANCE_PAD;
      }
      if (NameContainsCI(name, "flightstick") || NameContainsCI(name, "flight stick") ||
          NameContainsCI(name, "hotas")) {
        return XINPUT_DEVSUBTYPE_FLIGHT_STICK;
      }
      if (NameContainsCI(name, "arcadepad") || NameContainsCI(name, "arcade pad")) {
        return XINPUT_DEVSUBTYPE_ARCADE_PAD;
      }
      if (NameContainsCI(name, "arcade")) {
        return XINPUT_DEVSUBTYPE_ARCADE_STICK;
      }
      return XINPUT_DEVSUBTYPE_GAMEPAD;
    case SDL_JOYSTICK_TYPE_WHEEL:
      return XINPUT_DEVSUBTYPE_WHEEL;
    case SDL_JOYSTICK_TYPE_ARCADE_STICK:
      return XINPUT_DEVSUBTYPE_ARCADE_STICK;
    case SDL_JOYSTICK_TYPE_FLIGHT_STICK:
      return XINPUT_DEVSUBTYPE_FLIGHT_STICK;
    case SDL_JOYSTICK_TYPE_DANCE_PAD:
      return XINPUT_DEVSUBTYPE_DANCE_PAD;
    case SDL_JOYSTICK_TYPE_GUITAR:
      return XINPUT_DEVSUBTYPE_GUITAR;
    case SDL_JOYSTICK_TYPE_DRUM_KIT:
      return XINPUT_DEVSUBTYPE_DRUM_KIT;
    case SDL_JOYSTICK_TYPE_ARCADE_PAD:
      return XINPUT_DEVSUBTYPE_ARCADE_PAD;
    default:
      return XINPUT_DEVSUBTYPE_GAMEPAD;
  }
}

uint8_t GamepadSubType(SDL_Gamepad* gamepad) {
  return SdlTypeToXInputSubType(SDL_GetJoystickType(SDL_GetGamepadJoystick(gamepad)),
                                SDL_GetGamepadName(gamepad));
}

}  // namespace

SDLInputDriver::SDLInputDriver(rex::ui::Window* window, size_t window_z_order)
    : InputDriver(window, window_z_order),
      sdl_events_initialized_(false),
      SDL_Gamepad_initialized_(false),
      sdl_events_unflushed_(0),
      sdl_pumpevents_queued_(false),
      controllers_(),
      controllers_mutex_() {}

SDLInputDriver::~SDLInputDriver() {
  DetachFromWindow();
  StopHidWorker();
}

X_STATUS SDLInputDriver::Setup() {
  if (!TestSDLVersion()) {
    return X_STATUS_UNSUCCESSFUL;
  }

  return X_STATUS_SUCCESS;
}

void SDLInputDriver::OnWindowAvailable(rex::ui::Window* window) {
  if (window && !attached_window_) {
    attached_window_ = window;
    window->AddListener(this);
    window->app_context().CallInUIThreadSynchronous([this]() {
      // Initialize SDL events subsystem
      if (!SDL_InitSubSystem(SDL_INIT_EVENTS)) {
        REXLOG_ERROR("SDL: Failed to init events subsystem: {}", SDL_GetError());
        return;
      }
      sdl_events_initialized_ = true;
      pending_events_.reserve(64);

      // With an event watch we will always get notified, even if the event queue
      // is full, which can happen if another subsystem does not clear its events.
      SDL_AddEventWatch(EventWatch, this);

      // Initialize game controller subsystem
      // Optional native Steam Controller access; do not change the established
      // Steam mouse/gamepad hybrid path unless the application opts in.
      if (NativeSteamRequested()) {
        AllowNativeSteamDevices();
        // The old private keepalive hint depended on a vendor SDL patch.
        // Stock 1.6 SDL does not consume it; do not imply that it is active.
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAM, "1");
        // Deck has a separate physical HID driver. Proton must expose the raw
        // device before this process starts; hints cannot unhide Wine devices.
        // Keep the existing native-input opt-in and explicit SDL hint priority.
        SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAMDECK, "1");
      }
      if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        REXLOG_ERROR("SDL: Failed to init gamecontroller subsystem: {}", SDL_GetError());
        return;
      }
      SDL_Gamepad_initialized_ = true;
      StartHidWorker();

      // Load custom controller mappings if available
      if (!REXCVAR_GET(hid_mappings_file).empty()) {
        // UTF-8, as SDL_AddGamepadMappingsFromFile takes it.
        std::filesystem::path mappings_path = rex::to_path(REXCVAR_GET(hid_mappings_file));
        if (!std::filesystem::exists(mappings_path)) {
          REXLOG_WARN("SDL GameControllerDB: file '{}' does not exist.",
                      REXCVAR_GET(hid_mappings_file));
        } else {
          auto mappings_result =
              SDL_AddGamepadMappingsFromFile(REXCVAR_GET(hid_mappings_file).c_str());
          if (mappings_result < 0) {
            REXLOG_ERROR("SDL GameControllerDB: error loading file '{}': {}.",
                         REXCVAR_GET(hid_mappings_file), SDL_GetError());
          } else {
            REXLOG_INFO("SDL GameControllerDB: loaded {} mappings.", mappings_result);
          }
        }
      }
      REXLOG_INFO("SDL input driver initialized successfully");
    });
  }
}

bool SDLInputDriver::EventWatch(void* userdata, SDL_Event* event) {
  if (!userdata || !event) {
    assert_always();
    return false;
  }

  const auto type = event->type;
  if (type < SDL_EVENT_JOYSTICK_AXIS_MOTION || type >= SDL_EVENT_FINGER_DOWN) {
    return false;
  }

  // If another part of rex uses another SDL subsystem that generates
  // events, this may seem like a bad idea. They will however not
  // subscribe to controller events so we get away with that.
  const auto driver = static_cast<SDLInputDriver*>(userdata);
  driver->HandleEvent(*event);

  return false;
}

void SDLInputDriver::OnClosing(rex::ui::UIEvent&) {
  DetachFromWindow();
}

void SDLInputDriver::OnDestroying(rex::ui::UIEvent&) {
  DetachFromWindow();
}

void SDLInputDriver::DetachFromWindow() {
  rex::ui::Window* window = attached_window_;
  if (!window) {
    return;
  }
  window->app_context().CallInUIThreadSynchronous([this, window]() {
    if (!attached_window_) {
      return;
    }
    window->RemoveListener(this);
    if (sdl_events_initialized_) {
      // Waits for a callback running on another thread, so none reaches this driver later.
      SDL_RemoveEventWatch(EventWatch, this);
    }
    if (sdl_pumpevents_queued_) {
      window->app_context().ExecutePendingFunctionsFromUIThread();
    }
    StopHidWorker();
    for (auto& controller : controllers_) {
      SDL_CloseGamepad(controller.sdl);
    }
    controllers_.clear();
    for (SDL_Gamepad* opened : opened_gamepads_) {
      SDL_CloseGamepad(opened);
    }
    opened_gamepads_.clear();
    if (SDL_Gamepad_initialized_) {
      SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
      SDL_Gamepad_initialized_ = false;
    }
    if (sdl_events_initialized_) {
      SDL_QuitSubSystem(SDL_INIT_EVENTS);
      sdl_events_initialized_ = false;
    }
    attached_window_ = nullptr;
  });
}

void SDLInputDriver::OnLostFocus(rex::ui::UISetupEvent&) { DiscardPendingState(); }

void SDLInputDriver::OnGotFocus(rex::ui::UISetupEvent&) { DiscardPendingState(); }

void SDLInputDriver::EnumerateDevices(std::vector<DeviceInfo>& out) {
  // Polling can start before the window exists and the subsystems are up.
  if (!sdl_events_initialized_ || !SDL_Gamepad_initialized_) {
    return;
  }

  auto guard = DrainAndLock();

  const bool native_steam = NativeSteamRequested() &&
      std::any_of(controllers_.begin(), controllers_.end(), [](const auto& pad) {
        return !SteamVirtual(pad.sdl) && SDL_GetGamepadVendor(pad.sdl) == 0x28de &&
               SDL_GamepadHasSensor(pad.sdl, SDL_SENSOR_GYRO);
      });
  for (const auto& controller : controllers_) {
    // Only omit a positively identified Steam virtual pad while its physical
    // motion-capable counterpart is available. Real Xbox pads remain usable.
    if (native_steam && SteamVirtual(controller.sdl)) continue;
    DeviceInfo info;
    info.id = controller.id;
    const char* name = SDL_GetGamepadName(controller.sdl);
    info.name = name ? name : "";
    char guid_text[33] = {};
    SDL_GUIDToString(SDL_GetJoystickGUID(SDL_GetGamepadJoystick(controller.sdl)), guid_text,
                     static_cast<int>(sizeof(guid_text)));
    info.guid = guid_text;
    info.subtype = GamepadSubType(controller.sdl);
    info.synthetic = false;
    const SDL_GamepadType type = SDL_GetGamepadType(controller.sdl);
    info.playstation = type == SDL_GAMEPAD_TYPE_PS3 || type == SDL_GAMEPAD_TYPE_PS4 ||
                       type == SDL_GAMEPAD_TYPE_PS5;
    out.push_back(info);
  }
}

X_RESULT SDLInputDriver::GetDeviceCapabilities(DeviceId id, uint32_t flags,
                                               X_INPUT_CAPABILITIES* out_caps) {
  assert(sdl_events_initialized_ && SDL_Gamepad_initialized_);
  if (!out_caps) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  QueueControllerUpdate();

  auto guard = DrainAndLock();

  auto controller = FindController(id);
  if (!controller) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  // Unfortunately drivers can't present all information immediately (e.g.
  // battery information) so this needs to be refreshed every time.
  UpdateXCapabilities(*controller);

  std::memcpy(out_caps, &controller->caps, sizeof(*out_caps));

  return X_ERROR_SUCCESS;
}

X_RESULT SDLInputDriver::GetDeviceState(DeviceId id, X_INPUT_STATE* out_state) {
  return ReadDeviceState(id, out_state, false);
}

X_RESULT SDLInputDriver::GetDeviceStateForUI(DeviceId id, X_INPUT_STATE* out_state) {
  return ReadDeviceState(id, out_state, true);
}

void SDLInputDriver::DiscardPendingState() {
  motion_focus_floor_.store(SDL_GetTicksNS());
  auto guard = DrainAndLock();
  for (auto& controller : controllers_) {
    controller.taps.Clear();
  }
}

X_RESULT SDLInputDriver::ReadDeviceState(DeviceId id, X_INPUT_STATE* out_state, bool for_ui) {
  assert(sdl_events_initialized_ && SDL_Gamepad_initialized_);
  const bool is_active = this->is_active();
  if (is_active) {
    QueueControllerUpdate();
  }

  auto guard = DrainAndLock();

  auto controller = FindController(id);
  if (!controller) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  if (rex::cvar::GetFlagInfo("pdz_gyro_mode") &&
      rex::cvar::Query<std::string>("pdz_gyro_mode") == "off") {
    for (auto sensor : {SDL_SENSOR_GYRO, SDL_SENSOR_ACCEL}) {
      if (SDL_GamepadSensorEnabled(controller->sdl, sensor))
        SDL_SetGamepadSensorEnabled(controller->sdl, sensor, false);
    }
  }

  // Make sure packet_number is only incremented by 1, even if there have been
  // multiple updates between GetState calls. Also track `is_active` to
  // increment the packet number if it changed.
  if (!is_active) {
    controller->taps.Clear();
  }
  const uint16_t buttons = is_active ? controller->taps.Read(controller->state.gamepad.buttons, for_ui) : 0;
  if (!for_ui && ((is_active != controller->is_active) || (is_active && controller->state_changed) ||
                  buttons != controller->last_guest_buttons)) {
    controller->state.packet_number++;
    controller->is_active = is_active;
    controller->state_changed = false;
    controller->last_guest_buttons = buttons;
  }
  std::memcpy(out_state, &controller->state, sizeof(*out_state));
  out_state->gamepad.buttons = buttons;
  if (!is_active) {
    // Simulate an "untouched" controller. When we become active again the
    // pressed buttons aren't lost and will be visible again.
    std::memset(&out_state->gamepad, 0, sizeof(out_state->gamepad));
  }
  return X_ERROR_SUCCESS;
}
bool SDLInputDriver::GetDeviceMotion(DeviceId id, MotionSample& out) {
  out = {};
  auto guard = DrainAndLock();
  auto* controller = FindController(id);
  if (!controller || !SDL_GamepadHasSensor(controller->sdl, SDL_SENSOR_GYRO)) return false;
  if (!SDL_GamepadSensorEnabled(controller->sdl, SDL_SENSOR_GYRO) &&
      !SDL_SetGamepadSensorEnabled(controller->sdl, SDL_SENSOR_GYRO, true)) return false;
  if (SDL_GamepadHasSensor(controller->sdl, SDL_SENSOR_ACCEL) &&
      !SDL_GamepadSensorEnabled(controller->sdl, SDL_SENSOR_ACCEL))
    SDL_SetGamepadSensorEnabled(controller->sdl, SDL_SENSOR_ACCEL, true);
  if (attached_window_ && attached_window_->HasFocus() && controller->motion.timestamp_ns > motion_focus_floor_ &&
      SDL_GetTicksNS() - controller->motion.timestamp_ns <= 100000000ULL)
    out = controller->motion;
  return true;
}

void SDLInputDriver::GetDeviceMotionSamples(DeviceId id,uint64_t after,std::vector<MotionSample>& out) {
  out.clear();auto guard=DrainAndLock();auto* controller=FindController(id);
  if(!controller||!attached_window_||!attached_window_->HasFocus())return;
  const auto now=SDL_GetTicksNS();
  for(const auto& sample:controller->motion_samples)
    if(sample.timestamp_ns>std::max(after,motion_focus_floor_.load())&&now>=sample.timestamp_ns&&now-sample.timestamp_ns<=100000000ULL)
      out.push_back(sample);
}
uint64_t SDLInputDriver::GetDeviceExtraButtons(DeviceId id) {
  auto guard = DrainAndLock();
  auto* controller = FindController(id);
  return controller && is_active() ? controller->extra_buttons : 0;
}
NativeInputCapabilities SDLInputDriver::GetDeviceNativeCapabilities(DeviceId id) {
  auto guard = DrainAndLock();
  auto* controller = FindController(id);
  if (!controller) return {};
  NativeInputCapabilities capabilities;
  capabilities.gyro = SDL_GamepadHasSensor(controller->sdl, SDL_SENSOR_GYRO);
  capabilities.accelerometer = SDL_GamepadHasSensor(controller->sdl, SDL_SENSOR_ACCEL);
  const char* name = SDL_GetGamepadName(controller->sdl);
  capabilities.steam_controller = SDL_GetGamepadVendor(controller->sdl) == 0x28DE &&
      (NameContainsCI(name, "steam controller") || NameContainsCI(name, "steam deck"));
  capabilities.quick_access = capabilities.steam_controller &&
      SDL_GamepadHasButton(controller->sdl, SDL_GAMEPAD_BUTTON_MISC1);
  for (int button = SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1; button < SDL_GAMEPAD_BUTTON_COUNT; ++button)
    if (SDL_GamepadHasButton(controller->sdl, static_cast<SDL_GamepadButton>(button)))
      capabilities.extra_buttons |= uint64_t(1) << button;
  const int touchpads = SDL_GetNumGamepadTouchpads(controller->sdl);
  for (int touchpad = 0; touchpad < std::min(touchpads, 2); ++touchpad)
    capabilities.extra_buttons |= uint64_t(1) << (26 + touchpad);
  return capabilities; // Detection never enables sensors or changes input state.
}

X_RESULT SDLInputDriver::SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration) {
  assert(sdl_events_initialized_ && SDL_Gamepad_initialized_);

  const uint32_t gain = REXCVAR_GET(pdz_rumble_strength);
  X_INPUT_VIBRATION scaled = *vibration;
  scaled.left_motor_speed = uint16_t(uint32_t(scaled.left_motor_speed) * gain / 100);
  scaled.right_motor_speed = uint16_t(uint32_t(scaled.right_motor_speed) * gain / 100);
  vibration = &scaled;
  QueueControllerUpdate();

  SDL_JoystickID instance_id = 0;
  {
    auto guard = DrainAndLock();
    auto controller = FindController(id);
    if (!controller) {
      return X_ERROR_DEVICE_NOT_CONNECTED;
    }
    instance_id = SDL_GetJoystickID(SDL_GetGamepadJoystick(controller->sdl));
    // Track the accepted request for the gyro rumble filter. The upstream HID
    // worker still owns actual motor delivery.
    controller->motion.rumble_strength =
        static_cast<float>(std::max(uint16_t(vibration->left_motor_speed),
                                    uint16_t(vibration->right_motor_speed))) / 65535.f;
    controller->motion.rumble_timestamp_ns = SDL_GetTicksNS();
  }

  {
    std::lock_guard<std::mutex> lock(hid_mutex_);
    if (hid_exit_requested_) {
      return X_ERROR_SUCCESS;
    }
    hid_rumble_[instance_id] = {vibration->left_motor_speed, vibration->right_motor_speed};
  }
  hid_cv_.notify_one();
  return X_ERROR_SUCCESS;
}

void SDLInputDriver::StopVibrationForExit() {
  if (!hid_worker_.joinable()) return;
  std::unique_lock lock(hid_mutex_, std::try_to_lock);
  if (!lock.owns_lock()) return;
  hid_exit_requested_ = true;
  hid_rumble_.clear();
  hid_cv_.notify_one();
  hid_cv_.wait_for(lock, std::chrono::milliseconds(500), [this] { return hid_exit_done_; });
}

X_RESULT SDLInputDriver::GetDeviceKeystroke(DeviceId id, uint32_t flags,
                                            X_INPUT_KEYSTROKE* out_keystroke) {
  // TODO(JoelLinn): Figure out the flags
  // https://github.com/evilC/UCR/blob/0489929e2a8e39caa3484c67f3993d3fba39e46f/Libraries/XInput.ahk#L85-L98
  assert(sdl_events_initialized_ && SDL_Gamepad_initialized_);
  if (!out_keystroke) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  // The order of this list is also the order in which events are send if
  // multiple buttons change at once.
  static_assert(sizeof(X_INPUT_GAMEPAD::buttons) == 2);
  static constexpr std::array<rex::ui::VirtualKey, 34> kVkLookup = {
      // 00 - True buttons from xinput button field
      rex::ui::VirtualKey::kXInputPadDpadUp,
      rex::ui::VirtualKey::kXInputPadDpadDown,
      rex::ui::VirtualKey::kXInputPadDpadLeft,
      rex::ui::VirtualKey::kXInputPadDpadRight,
      rex::ui::VirtualKey::kXInputPadStart,
      rex::ui::VirtualKey::kXInputPadBack,
      rex::ui::VirtualKey::kXInputPadLThumbPress,
      rex::ui::VirtualKey::kXInputPadRThumbPress,
      rex::ui::VirtualKey::kXInputPadLShoulder,
      rex::ui::VirtualKey::kXInputPadRShoulder,
      rex::ui::VirtualKey::kNone, /* Guide has no VK */
      rex::ui::VirtualKey::kNone, /* Unknown */
      rex::ui::VirtualKey::kXInputPadA,
      rex::ui::VirtualKey::kXInputPadB,
      rex::ui::VirtualKey::kXInputPadX,
      rex::ui::VirtualKey::kXInputPadY,
      // 16 - Fake buttons generated from analog inputs
      rex::ui::VirtualKey::kXInputPadLTrigger,
      rex::ui::VirtualKey::kXInputPadRTrigger,
      // 18
      rex::ui::VirtualKey::kXInputPadLThumbUp,
      rex::ui::VirtualKey::kXInputPadLThumbDown,
      rex::ui::VirtualKey::kXInputPadLThumbRight,
      rex::ui::VirtualKey::kXInputPadLThumbLeft,
      rex::ui::VirtualKey::kXInputPadLThumbUpLeft,
      rex::ui::VirtualKey::kXInputPadLThumbUpRight,
      rex::ui::VirtualKey::kXInputPadLThumbDownRight,
      rex::ui::VirtualKey::kXInputPadLThumbDownLeft,
      // 26
      rex::ui::VirtualKey::kXInputPadRThumbUp,
      rex::ui::VirtualKey::kXInputPadRThumbDown,
      rex::ui::VirtualKey::kXInputPadRThumbRight,
      rex::ui::VirtualKey::kXInputPadRThumbLeft,
      rex::ui::VirtualKey::kXInputPadRThumbUpLeft,
      rex::ui::VirtualKey::kXInputPadRThumbUpRight,
      rex::ui::VirtualKey::kXInputPadRThumbDownRight,
      rex::ui::VirtualKey::kXInputPadRThumbDownLeft,
  };

  auto is_active = this->is_active();

  if (is_active) {
    QueueControllerUpdate();
  }

  auto guard = DrainAndLock();

  auto controller = FindController(id);
  if (!controller) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  // If input is not active (e.g. due to a dialog overlay), force buttons to
  // "unpressed". The algorithm will automatically send UP events when
  // 'is_active()' goes low and DOWN events when it goes high again.
  const uint64_t curr_butts =
      is_active ? (static_cast<uint64_t>(static_cast<uint16_t>(controller->state.gamepad.buttons)) |
                   AnalogToKeyfield(controller->state.gamepad))
                : uint64_t(0);
  KeystrokeState& last = controller->keystroke;

  // Handle repeating
  auto guest_now = rex::chrono::Clock::QueryGuestUptimeMillis();
  static_assert(HID_SDL_REPEAT_DELAY >= HID_SDL_REPEAT_RATE);
  // A button let go while the title wasn't polling gets its up event below
  // rather than a repeat.
  const bool repeat_held = (curr_butts >> last.repeat_butt_idx) & 1;
  if (repeat_held && last.repeat_state == RepeatState::Waiting &&
      (last.repeat_time + HID_SDL_REPEAT_DELAY < guest_now)) {
    last.repeat_state = RepeatState::Repeating;
  }
  if (repeat_held && last.repeat_state == RepeatState::Repeating &&
      (last.repeat_time + HID_SDL_REPEAT_RATE < guest_now)) {
    last.repeat_time = guest_now;
    rex::ui::VirtualKey vk = kVkLookup.at(last.repeat_butt_idx);
    assert_true(vk != rex::ui::VirtualKey::kNone);
    out_keystroke->virtual_key = uint16_t(vk);
    out_keystroke->unicode = 0;
    // InputSystem stamps the guest user this device is assigned to.
    out_keystroke->user_index = 0;
    out_keystroke->hid_code = 0;
    out_keystroke->flags = X_INPUT_KEYSTROKE_KEYDOWN | X_INPUT_KEYSTROKE_REPEAT;
    return X_ERROR_SUCCESS;
  }

  auto butts_changed = curr_butts ^ last.buttons;
  if (!butts_changed) {
    return X_ERROR_EMPTY;
  }

  // First try to clear buttons with up events. This is to match xinput
  // behavior when transitioning thumb sticks, e.g. so that THUMB_UPLEFT is
  // up before THUMB_LEFT is down.
  for (auto [clear_pass, pass] = std::tuple{true, 0}; pass < 2; clear_pass = false, pass++) {
    for (uint8_t i = 0; i < uint8_t(std::size(kVkLookup)); i++) {
      auto fbutton = uint64_t(1) << i;
      if (!(butts_changed & fbutton)) {
        continue;
      }
      rex::ui::VirtualKey vk = kVkLookup.at(i);
      if (vk == rex::ui::VirtualKey::kNone) {
        continue;
      }

      out_keystroke->virtual_key = uint16_t(vk);
      out_keystroke->unicode = 0;
      out_keystroke->user_index = 0;
      out_keystroke->hid_code = 0;

      bool is_pressed = curr_butts & fbutton;
      if (clear_pass && !is_pressed) {
        // up
        out_keystroke->flags = X_INPUT_KEYSTROKE_KEYUP;
        last.buttons &= ~fbutton;
        last.repeat_state = RepeatState::Idle;
        return X_ERROR_SUCCESS;
      }
      if (!clear_pass && is_pressed) {
        // down
        out_keystroke->flags = X_INPUT_KEYSTROKE_KEYDOWN;
        last.buttons |= fbutton;
        last.repeat_state = RepeatState::Waiting;
        last.repeat_butt_idx = i;
        last.repeat_time = guest_now;
        return X_ERROR_SUCCESS;
      }
    }
  }
  return X_ERROR_EMPTY;
}

void SDLInputDriver::HandleEvent(const SDL_Event& event) {
  // This callback will likely run on the thread that posts the event, which
  // may be a dedicated thread SDL has created for the joystick subsystem.

  // Event queue should never be (this) full
  assert(SDL_PeepEvents(nullptr, 0, SDL_PEEKEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) < 0xFFFF);

  // The queue could grow up to 3.5MB since it is never polled.
  if (++sdl_events_unflushed_ > 64) {
    SDL_FlushEvents(SDL_EVENT_JOYSTICK_AXIS_MOTION, SDL_EVENT_FINGER_DOWN - 1);
    sdl_events_unflushed_ = 0;
  }

  // Buffer only - no controllers_mutex_ acquisition here.
  // This breaks the lock ordering inversion between controllers_mutex_ and
  // SDL's internal joystick lock that caused deadlocks.
  std::lock_guard<std::mutex> guard(event_queue_mutex_);
  pending_events_.push_back(event);
}

std::unique_lock<std::mutex> SDLInputDriver::DrainAndLock() {
  std::vector<SDL_Event> events;
  std::vector<SDL_Gamepad*> opened;
  {
    std::lock_guard<std::mutex> guard(event_queue_mutex_);
    events.swap(pending_events_);
    opened.swap(opened_gamepads_);
  }
  std::unique_lock<std::mutex> guard(controllers_mutex_);
  // Before the events, so a pad's removal finds it.
  for (SDL_Gamepad* controller : opened) {
    if (SDL_GamepadConnected(controller)) {
      OnControllerDeviceOpenedLocked(controller);
    } else {
      // Gone while it was being opened: its removal has already passed.
      std::lock_guard<std::mutex> lock(hid_mutex_);
      hid_close_queue_.push_back(controller);
      hid_cv_.notify_one();
    }
  }
  for (const auto& event : events) {
    ProcessEventLocked(event);
  }
  return guard;
}

void SDLInputDriver::ProcessEventLocked(const SDL_Event& event) {
  switch (event.type) {
    case SDL_EVENT_JOYSTICK_ADDED:
      OnJoystickDeviceAddedLocked(event);
      break;
    case SDL_EVENT_GAMEPAD_ADDED:
      OnControllerDeviceAddedLocked(event);
      break;
    case SDL_EVENT_GAMEPAD_REMOVED:
      OnControllerDeviceRemovedLocked(event);
      break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
      OnControllerDeviceAxisMotionLocked(event);
      break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
      OnControllerDeviceButtonChangedLocked(event);
      break;
    case SDL_EVENT_GAMEPAD_SENSOR_UPDATE:
      if (event.gsensor.sensor == SDL_SENSOR_GYRO) {
        if (auto index = GetControllerIndexFromInstanceID(event.gsensor.which)) {
          auto& sample = controllers_[*index].motion;
          sample.pitch = event.gsensor.data[0]; sample.yaw = event.gsensor.data[1];
          sample.roll = event.gsensor.data[2]; sample.timestamp_ns = event.gsensor.timestamp;
          auto& queue=controllers_[*index].motion_samples;
          // Non-consuming history: overlay polling must not steal guest samples.
          if(queue.empty()||sample.timestamp_ns>queue.back().timestamp_ns)queue.push_back(sample);
          while(queue.size()>256)queue.pop_front();
        }
      } else if (event.gsensor.sensor == SDL_SENSOR_ACCEL) {
        if (auto index = GetControllerIndexFromInstanceID(event.gsensor.which)) {
          auto& sample = controllers_[*index].motion;
          sample.accel_x = event.gsensor.data[0]; sample.accel_y = event.gsensor.data[1];
          sample.accel_z = event.gsensor.data[2]; sample.accel_timestamp_ns = event.gsensor.timestamp;
        }
      }
      break;
    case SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN:
    case SDL_EVENT_GAMEPAD_TOUCHPAD_UP:
    case SDL_EVENT_GAMEPAD_TOUCHPAD_MOTION:
      if (event.gtouchpad.touchpad >= 0 && event.gtouchpad.touchpad < 2 && event.gtouchpad.finger == 0) {
        if (auto index = GetControllerIndexFromInstanceID(event.gtouchpad.which)) {
          auto& controller = controllers_[*index];
          const uint64_t bit = uint64_t(1) << (26 + event.gtouchpad.touchpad);
          if (event.type == SDL_EVENT_GAMEPAD_TOUCHPAD_UP) controller.extra_buttons &= ~bit;
          else controller.extra_buttons |= bit;
          controller.state_changed = true;
        }
      }
      break;
    default:
      break;
  }
}

void SDLInputDriver::OnJoystickDeviceAddedLocked(const SDL_Event& event) {
  // Devices SDL cannot promote to a gamepad, such as some guitars and drum
  // kits, never reach the gamepad event and would otherwise vanish silently.
  const SDL_JoystickID id = event.jdevice.which;
  const char* name = SDL_GetJoystickNameForID(id);
  char guid_text[33] = {};
  SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid_text, static_cast<int>(sizeof(guid_text)));
  const bool is_gamepad = SDL_IsGamepad(id);
  REXLOG_INFO(
      "SDL JoystickAdded: \"{}\", VendorID(0x{:04X}), ProductID(0x{:04X}), GUID({}), "
      "HasGamepadMapping({})",
      name ? name : "?", SDL_GetJoystickVendorForID(id), SDL_GetJoystickProductForID(id), guid_text,
      is_gamepad);
  if (!is_gamepad) {
    REXLOG_WARN(
        "SDL JoystickAdded: \"{}\" has no gamepad mapping, so it will not be usable. Add one to "
        "the file named by --hid_mappings_file.",
        name ? name : "?");
  }
}

void SDLInputDriver::OnControllerDeviceAddedLocked(const SDL_Event& event) {
  {
    std::lock_guard<std::mutex> lock(hid_mutex_);
    hid_open_queue_.push_back(event.gdevice.which);
  }
  hid_cv_.notify_one();
}

void SDLInputDriver::OnControllerDeviceOpenedLocked(SDL_Gamepad* controller) {
  char guid_text[33] = {};
  SDL_GUIDToString(SDL_GetJoystickGUID(SDL_GetGamepadJoystick(controller)), guid_text,
                   static_cast<int>(sizeof(guid_text)));
  const SDL_JoystickType joy_type = SDL_GetJoystickType(SDL_GetGamepadJoystick(controller));
  const uint8_t subtype = GamepadSubType(controller);
  REXLOG_INFO(
      "SDL OnControllerDeviceAdded: \"{}\", "
      "JoystickType({}), "
      "GameControllerType({}), "
      "XInputSubType({} = 0x{:02X}), "
      "VendorID(0x{:04X}), "
      "ProductID(0x{:04X}), "
      "GUID({})",
      SDL_GetGamepadName(controller), JoystickTypeName(joy_type),
      static_cast<int>(SDL_GetGamepadType(controller)), XInputSubTypeName(subtype), subtype,
      SDL_GetGamepadVendor(controller), SDL_GetGamepadProduct(controller), guid_text);

  // SDL_GetGamepadPlayerIndex is deliberately ignored: on Windows it reports
  // the XInput user index the OS assigned, which is unrelated to connection
  // order and leaves non-XInput pads unnumbered.
  ControllerState state = {};
  state.sdl = controller;
  state.id = AllocateDeviceId();
  state.state_changed = true;  // XInput starts with packet_number = 1
  UpdateXCapabilities(state);
  controllers_.push_back(state);

  const int ordinal = static_cast<int>(controllers_.size()) - 1;
  SDL_SetGamepadPlayerIndex(controller, ordinal);

  REXLOG_INFO("SDL OnControllerDeviceAdded: connection order {}, device {}.", ordinal,
              static_cast<uint64_t>(state.id));
  const char* mapping = SDL_GetGamepadMapping(controller);
  REXLOG_INFO("SDL Controller {}: {}", ordinal, mapping ? mapping : "<none>");
}

void SDLInputDriver::OnControllerDeviceRemovedLocked(const SDL_Event& event) {
  auto idx = GetControllerIndexFromInstanceID(event.gdevice.which);
  if (!idx) {
    // Expected when the pad was never opened, e.g. it had no gamepad mapping.
    REXLOG_WARN("SDL OnControllerDeviceRemoved: Ignored, instance_id({}) not in use.",
                event.gdevice.which);
    return;
  }
  SDL_Gamepad* removed = controllers_.at(*idx).sdl;
  const char* removed_name = SDL_GetGamepadName(removed);
  char removed_guid[33] = {};
  SDL_GUIDToString(SDL_GetJoystickGUID(SDL_GetGamepadJoystick(removed)), removed_guid,
                   static_cast<int>(sizeof(removed_guid)));
  REXLOG_INFO("SDL OnControllerDeviceRemoved: \"{}\", GUID({}).", removed_name ? removed_name : "?",
              removed_guid);
  {
    std::lock_guard<std::mutex> lock(hid_mutex_);
    hid_close_queue_.push_back(removed);
  }
  hid_cv_.notify_one();
  controllers_.erase(controllers_.begin() + static_cast<ptrdiff_t>(*idx));

  // LEDs only. Guest user assignment does not shift, because InputSystem holds
  // each device's ordinal.
  for (size_t i = 0; i < controllers_.size(); i++) {
    SDL_SetGamepadPlayerIndex(controllers_[i].sdl, static_cast<int>(i));
  }
  REXLOG_INFO("SDL OnControllerDeviceRemoved: {} device(s) remain.", controllers_.size());
}

void SDLInputDriver::StartHidWorker() {
  if (hid_worker_.joinable()) {
    return;
  }
  hid_worker_stop_ = false;
  hid_worker_ = std::thread([this]() { HidWorkerMain(); });
}

void SDLInputDriver::StopHidWorker() {
  if (!hid_worker_.joinable()) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(hid_mutex_);
    hid_worker_stop_ = true;
  }
  hid_cv_.notify_one();
  hid_worker_.join();
}

void SDLInputDriver::HidWorkerMain() {
  std::unordered_set<SDL_JoystickID> rumbling;
  std::unique_lock<std::mutex> lock(hid_mutex_);
  for (;;) {
    hid_cv_.wait(lock, [this]() {
      return hid_worker_stop_ || (hid_exit_requested_ && !hid_exit_done_) || !hid_open_queue_.empty() || !hid_rumble_.empty() ||
             !hid_close_queue_.empty();
    });
    const bool stop = hid_worker_stop_;
    const bool exiting = hid_exit_requested_;
    std::vector<SDL_JoystickID> opens;
    opens.swap(hid_open_queue_);
    std::unordered_map<SDL_JoystickID, RumbleRequest> rumbles;
    rumbles.swap(hid_rumble_);
    std::vector<SDL_Gamepad*> closes;
    closes.swap(hid_close_queue_);
    lock.unlock();

    for (SDL_JoystickID instance_id : opens) {
      if (stop || exiting) {
        break;
      }
      SDL_Gamepad* controller = SDL_OpenGamepad(instance_id);
      if (!controller) {
        REXLOG_ERROR("SDL: failed to open gamepad {}: {}", instance_id, SDL_GetError());
        continue;
      }
      std::lock_guard<std::mutex> events_lock(event_queue_mutex_);
      opened_gamepads_.push_back(controller);
    }
    if (exiting || stop) {
      for (SDL_JoystickID id : rumbling) {
        if (auto* controller = SDL_GetGamepadFromID(id)) {
          SDL_RumbleGamepad(controller, 0, 0, 0);
        }
      }
      rumbling.clear();
      rumbles.clear();
    }
    for (const auto& [instance_id, rumble] : rumbles) {
      // XInput vibration holds until the guest changes it, but SDL rumble
      // expires, and a zero duration expires on the next SDL_UpdateJoysticks.
      // Arm it for SDL's maximum instead; each call cancels the previous effect.
      if (SDL_Gamepad* controller = SDL_GetGamepadFromID(instance_id)) {
        if (SDL_RumbleGamepad(controller, rumble.left, rumble.right, kRumbleDurationMs)) {
          if (rumble.left || rumble.right) {
            rumbling.insert(instance_id);
          } else {
            rumbling.erase(instance_id);
          }
        }
      }
    }
    for (SDL_Gamepad* controller : closes) {
      rumbling.erase(SDL_GetGamepadID(controller));
      SDL_CloseGamepad(controller);
    }

    lock.lock();
    if (exiting) {
      hid_exit_done_ = true;
      hid_cv_.notify_all();
    }
    if (stop) {
      return;
    }
  }
}

void SDLInputDriver::OnControllerDeviceAxisMotionLocked(const SDL_Event& event) {
  auto idx = GetControllerIndexFromInstanceID(event.gaxis.which);
  if (!idx) {
    // The pad can be removed between the event being posted and drained.
    return;
  }
  auto& pad = controllers_.at(*idx).state.gamepad;
  switch (event.gaxis.axis) {
    case SDL_GAMEPAD_AXIS_LEFTX:
      pad.thumb_lx = event.gaxis.value;
      break;
    case SDL_GAMEPAD_AXIS_LEFTY:
      pad.thumb_ly = ~event.gaxis.value;
      break;
    case SDL_GAMEPAD_AXIS_RIGHTX:
      pad.thumb_rx = event.gaxis.value;
      break;
    case SDL_GAMEPAD_AXIS_RIGHTY:
      pad.thumb_ry = ~event.gaxis.value;
      break;
    case SDL_GAMEPAD_AXIS_LEFT_TRIGGER:
      pad.left_trigger = static_cast<uint8_t>(event.gaxis.value >> 7);
      break;
    case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER:
      pad.right_trigger = static_cast<uint8_t>(event.gaxis.value >> 7);
      break;
    default:
      assert_always();
      break;
  }
  controllers_.at(*idx).state_changed = true;
}

void SDLInputDriver::OnControllerDeviceButtonChangedLocked(const SDL_Event& event) {
  // Define a lookup table to map between SDL and XInput button codes.
  // These need to be in the order of the SDL_GamepadButton enum.
  static constexpr std::array<std::underlying_type<X_INPUT_GAMEPAD_BUTTON>::type, 21>
      xbutton_lookup = {
          // Standard buttons:
          X_INPUT_GAMEPAD_A,
          X_INPUT_GAMEPAD_B,
          X_INPUT_GAMEPAD_X,
          X_INPUT_GAMEPAD_Y,
          X_INPUT_GAMEPAD_BACK,
          X_INPUT_GAMEPAD_GUIDE,
          X_INPUT_GAMEPAD_START,
          X_INPUT_GAMEPAD_LEFT_THUMB,
          X_INPUT_GAMEPAD_RIGHT_THUMB,
          X_INPUT_GAMEPAD_LEFT_SHOULDER,
          X_INPUT_GAMEPAD_RIGHT_SHOULDER,
          X_INPUT_GAMEPAD_DPAD_UP,
          X_INPUT_GAMEPAD_DPAD_DOWN,
          X_INPUT_GAMEPAD_DPAD_LEFT,
          X_INPUT_GAMEPAD_DPAD_RIGHT,
          // There are additional buttons only available on some controllers.
          // For now just assign sensible defaults
          // Misc:
          X_INPUT_GAMEPAD_GUIDE,
          // Xbox Elite paddles:
          X_INPUT_GAMEPAD_Y,
          X_INPUT_GAMEPAD_B,
          X_INPUT_GAMEPAD_X,
          X_INPUT_GAMEPAD_A,
          // PS touchpad button
          X_INPUT_GAMEPAD_GUIDE,
      };
  static_assert(SDL_GAMEPAD_BUTTON_SOUTH == 0);
  static_assert(SDL_GAMEPAD_BUTTON_DPAD_RIGHT == 14);

  auto idx = GetControllerIndexFromInstanceID(event.gbutton.which);
  if (!idx) {
    // The pad can be removed between the event being posted and drained.
    return;
  }
  auto& controller = controllers_.at(*idx);

  uint16_t xbuttons = controller.state.gamepad.buttons;
  if (event.gbutton.button == SDL_GAMEPAD_BUTTON_MISC1 &&
      SDL_GetGamepadVendor(controller.sdl) == 0x28DE &&
      (NameContainsCI(SDL_GetGamepadName(controller.sdl), "steam controller") ||
       NameContainsCI(SDL_GetGamepadName(controller.sdl), "steam deck"))) {
    const uint64_t bit = uint64_t(1) << 28;
    if (event.gbutton.down) controller.extra_buttons |= bit;
    else controller.extra_buttons &= ~bit;
    controller.state_changed = true;
    return; // Native Quick Access is not the guide button or a gameplay binding.
  }
  if (event.gbutton.button >= SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1 && event.gbutton.button < 64) {
    const uint64_t bit = uint64_t(1) << event.gbutton.button;
    if (event.gbutton.down) controller.extra_buttons |= bit;
    else controller.extra_buttons &= ~bit;
    controller.state_changed = true;
    return; // Keep extended controls independent of ordinary face buttons.
  }
  // Lookup the XInput button code.
  if (event.gbutton.button >= xbutton_lookup.size()) {
    // A newer SDL Version may have added new buttons.
    REXLOG_INFO("SDL HID: Unknown button was pressed: {}.", event.gbutton.button);
    return;
  }
  auto xbutton = xbutton_lookup.at(event.gbutton.button);
  // Pressed or released?
  if (event.gbutton.down) {
    if (xbutton == X_INPUT_GAMEPAD_GUIDE && !REXCVAR_GET(guide_button)) {
      return;
    }
    controller.taps.Press(static_cast<uint16_t>(xbutton & ~xbuttons));
    xbuttons |= xbutton;
  } else {
    xbuttons &= ~xbutton;
  }
  controller.state.gamepad.buttons = xbuttons;
  controller.state_changed = true;
}

std::optional<size_t> SDLInputDriver::GetControllerIndexFromInstanceID(SDL_JoystickID instance_id) {
  // Loop through our controllers and try to match the given ID.
  for (size_t i = 0; i < controllers_.size(); i++) {
    auto controller = controllers_.at(i).sdl;
    auto joystick = SDL_GetGamepadJoystick(controller);
    assert(joystick);
    auto joy_instance_id = SDL_GetJoystickID(joystick);
    assert(joy_instance_id >= 0);
    if (joy_instance_id == instance_id) {
      return i;
    }
  }
  return std::nullopt;
}

SDLInputDriver::ControllerState* SDLInputDriver::FindController(DeviceId id) {
  if (id == DeviceId::kInvalid) {
    return nullptr;
  }
  for (auto& controller : controllers_) {
    if (controller.id == id) {
      return &controller;
    }
  }
  return nullptr;
}

DeviceId SDLInputDriver::AllocateDeviceId() {
  return static_cast<DeviceId>(next_device_id_++);
}

bool SDLInputDriver::TestSDLVersion() const {
  REXLOG_DEBUG("SDL: Using version {}.{}.{}", SDL_MAJOR_VERSION, SDL_MINOR_VERSION,
               SDL_MICRO_VERSION);
  return true;
}

void SDLInputDriver::UpdateXCapabilities(ControllerState& state) {
  assert(state.sdl);
  uint16_t cap_flags = 0x0;

  // The RAWINPUT driver combines and enhances input from different APIs. For
  // details, see `SDL_rawinputjoystick.c`. This correlation however has latency
  // which might confuse games calling `GetCapabilities()` (The power level is
  // only available after the controller has been "touched"). Generally that
  // should not be a problem, when in doubt disable the RAWINPUT driver via hint
  // (env var).

  SDL_Joystick* joystick = SDL_GetGamepadJoystick(state.sdl);
  if (SDL_GetJoystickConnectionState(joystick) == SDL_JOYSTICK_CONNECTION_WIRELESS) {
    cap_flags |= X_INPUT_CAPS_WIRELESS;
  } else {
    // Backends leaving the connection state UNKNOWN still report power.
    const SDL_PowerState power_state = SDL_GetJoystickPowerInfo(joystick, nullptr);
    if (power_state == SDL_POWERSTATE_ON_BATTERY || power_state == SDL_POWERSTATE_CHARGING ||
        power_state == SDL_POWERSTATE_CHARGED) {
      cap_flags |= X_INPUT_CAPS_WIRELESS;
    }
  }

  // Check if all navigational buttons are present
  static constexpr std::array<SDL_GamepadButton, 6> nav_buttons = {
      SDL_GAMEPAD_BUTTON_START,     SDL_GAMEPAD_BUTTON_BACK,      SDL_GAMEPAD_BUTTON_DPAD_UP,
      SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT,
  };
  for (auto it = nav_buttons.begin(); it < nav_buttons.end(); it++) {
    if (!SDL_GamepadHasButton(state.sdl, *it)) {
      cap_flags |= X_INPUT_CAPS_NO_NAVIGATION;
      break;
    }
  }

  auto& c = state.caps;
  c.type = XINPUT_DEVTYPE_GAMEPAD;
  c.sub_type = GamepadSubType(state.sdl);
  c.flags = cap_flags;
  c.gamepad.buttons = 0xF3FF | (REXCVAR_GET(guide_button) ? X_INPUT_GAMEPAD_GUIDE : 0x0);
  c.gamepad.left_trigger = 0xFF;
  c.gamepad.right_trigger = 0xFF;
  c.gamepad.thumb_lx = static_cast<int16_t>(0xFFFFu);
  c.gamepad.thumb_ly = static_cast<int16_t>(0xFFFFu);
  c.gamepad.thumb_rx = static_cast<int16_t>(0xFFFFu);
  c.gamepad.thumb_ry = static_cast<int16_t>(0xFFFFu);
  c.vibration.left_motor_speed = 0xFFFFu;
  c.vibration.right_motor_speed = 0xFFFFu;
}

void SDLInputDriver::QueueControllerUpdate() {
  // Pump SDL events to ensure controller state is up to date.
  bool is_queued = false;
  sdl_pumpevents_queued_.compare_exchange_strong(is_queued, true);
  if (!is_queued) {
    attached_window_->app_context().CallInUIThread([this]() {
      SDL_PumpEvents();
      sdl_pumpevents_queued_ = false;
    });
  }
}

// Check if the analog inputs exceed their thresholds to become a button press
// and build the bitfield.
inline uint64_t SDLInputDriver::AnalogToKeyfield(const X_INPUT_GAMEPAD& gamepad) const {
  uint64_t f = 0;

  f |= static_cast<uint64_t>(gamepad.left_trigger > HID_SDL_TRIGG_THRES) << 16;
  f |= static_cast<uint64_t>(gamepad.right_trigger > HID_SDL_TRIGG_THRES) << 17;

  auto thumb_x = static_cast<int16_t>(gamepad.thumb_lx);
  auto thumb_y = static_cast<int16_t>(gamepad.thumb_ly);
  for (size_t i = 0; i <= 8; i = i + 8) {
    uint64_t u = thumb_y > HID_SDL_THUMB_THRES;
    uint64_t d = thumb_y < ~HID_SDL_THUMB_THRES;
    uint64_t r = thumb_x > HID_SDL_THUMB_THRES;
    uint64_t l = thumb_x < ~HID_SDL_THUMB_THRES;
    if (u && l) {
      u = l = 0;
      f |= uint64_t(1) << (22 + i);
    }
    if (u && r) {
      u = r = 0;
      f |= uint64_t(1) << (23 + i);
    }
    if (d && r) {
      d = r = 0;
      f |= uint64_t(1) << (24 + i);
    }
    if (d && l) {
      d = l = 0;
      f |= uint64_t(1) << (25 + i);
    }
    f |= u << (18 + i);
    f |= d << (19 + i);
    f |= r << (20 + i);
    f |= l << (21 + i);

    thumb_x = static_cast<int16_t>(gamepad.thumb_rx);
    thumb_y = static_cast<int16_t>(gamepad.thumb_ry);
  }
  return f;
}

}  // namespace rex::input::sdl
