/**
 * @file        input/mnk/mnk_input_driver.cpp
 * @brief       Keyboard/mouse input driver implementation.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#include <rex/input/mnk/mnk_input_driver.h>
#include <rex/input/mnk/focus_recovery.h>
#include <rex/input/mnk/binding_math.h>

#include <rex/cvar.h>
#include <rex/input/input.h>
#include <rex/logging.h>
#include <rex/input/mnk/mnk_stick.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/virtual_key.h>
#include <rex/ui/window.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <optional>
#include <string_view>
#include <tuple>

REXCVAR_DEFINE_BOOL(mnk_mode, false, "Input", "Enable keyboard/mouse controller emulation");
REXCVAR_DEFINE_BOOL(mnk_mouse, false, "Input",
                    "Use the mouse for the right stick. Off means the right stick comes "
                    "from the keybind_rstick_* keys only");
REXCVAR_DEFINE_DOUBLE(mnk_sensitivity, 1.0, "Input", "Mouse sensitivity for right stick")
    .range(0.01, 10.0);
REXCVAR_DEFINE_BOOL(mnk_mouse_to_stick, true, "Input",
                    "Turn mouse movement into the right stick. Off when the title reads the mouse "
                    "itself (native mouse aim); mnk_mouse still captures the cursor");
REXCVAR_DEFINE_BOOL(mnk_mouse_speed, false, "Input",
                    "The mouse pushes the right stick by its speed, smoothed over the game's "
                    "polls (1000 pixels a second is half the stick at mnk_sensitivity 1), "
                    "instead of by the motion since the last poll. Steadier for games that poll "
                    "more than once a frame or turn slowly with small stick values");
REXCVAR_DEFINE_DOUBLE(mnk_stick_ramp, 0.0, "Input",
                      "Seconds the keys take to push the left stick from its first deflection "
                      "(60%) to full, and half that to let it go, so steering with keys is not "
                      "all or nothing. 0: the keys push it to full at once")
    .range(0.0, 2.0);

REXCVAR_DEFINE_STRING(keybind_a, "Space,Semicolon", "Input/Keybinds/Controller", "A button");
REXCVAR_DEFINE_STRING(keybind_b, "Backspace,Quote", "Input/Keybinds/Controller", "B button");
REXCVAR_DEFINE_STRING(keybind_x, "L", "Input/Keybinds/Controller", "X button");
REXCVAR_DEFINE_STRING(keybind_y, "P", "Input/Keybinds/Controller", "Y button");
REXCVAR_DEFINE_STRING(keybind_left_trigger, "Q,I", "Input/Keybinds/Controller", "Left trigger");
REXCVAR_DEFINE_STRING(keybind_right_trigger, "E,O", "Input/Keybinds/Controller", "Right trigger");
REXCVAR_DEFINE_STRING(keybind_left_shoulder, "1", "Input/Keybinds/Controller", "Left shoulder");
REXCVAR_DEFINE_STRING(keybind_right_shoulder, "3", "Input/Keybinds/Controller", "Right shoulder");
REXCVAR_DEFINE_STRING(keybind_lstick_up, "W", "Input/Keybinds/Controller", "Left stick up");
REXCVAR_DEFINE_STRING(keybind_lstick_down, "S", "Input/Keybinds/Controller", "Left stick down");
REXCVAR_DEFINE_STRING(keybind_lstick_left, "A", "Input/Keybinds/Controller", "Left stick left");
REXCVAR_DEFINE_STRING(keybind_lstick_right, "D", "Input/Keybinds/Controller", "Left stick right");
REXCVAR_DEFINE_STRING(keybind_lstick_press, "F", "Input/Keybinds/Controller", "Left stick press");
REXCVAR_DEFINE_STRING(keybind_rstick_up, "Up", "Input/Keybinds/Controller", "Right stick up");
REXCVAR_DEFINE_STRING(keybind_rstick_down, "Down", "Input/Keybinds/Controller", "Right stick down");
REXCVAR_DEFINE_STRING(keybind_rstick_left, "Left", "Input/Keybinds/Controller", "Right stick left");
REXCVAR_DEFINE_STRING(keybind_rstick_right, "Right", "Input/Keybinds/Controller",
                      "Right stick right");
REXCVAR_DEFINE_STRING(keybind_rstick_press, "K", "Input/Keybinds/Controller", "Right stick press");
REXCVAR_DEFINE_STRING(keybind_dpad_up, "Shift+Up", "Input/Keybinds/Controller", "D-pad up");
REXCVAR_DEFINE_STRING(keybind_dpad_down, "Shift+Down", "Input/Keybinds/Controller", "D-pad down");
REXCVAR_DEFINE_STRING(keybind_dpad_left, "Shift+Left", "Input/Keybinds/Controller", "D-pad left");
REXCVAR_DEFINE_STRING(keybind_dpad_right, "Shift+Right", "Input/Keybinds/Controller",
                      "D-pad right");
REXCVAR_DEFINE_STRING(keybind_back, "Tab,Z", "Input/Keybinds/Controller", "Back button");
REXCVAR_DEFINE_STRING(keybind_start, "Return,X", "Input/Keybinds/Controller", "Start button");
REXCVAR_DEFINE_STRING(keybind_guide, "", "Input/Keybinds/Controller", "Guide button");

REXCVAR_DEFINE_BOOL(mnk_passthrough, false, "Input",
                    "Surface raw keystrokes to the title instead of emulating a pad, for "
                    "titles that read a USB keyboard. Enables the device on its own");

namespace rex::input::mnk {
// Installed once before guest input polling begins; never mutated while polling.
static std::function<bool()> menu_navigation_callback;
void SetMenuNavigationCallback(std::function<bool()> callback) {
  menu_navigation_callback = std::move(callback);
}

using rex::ui::VirtualKey;

namespace {

// A single device, so its handle is a constant.
constexpr rex::input::DeviceId kMnkDevice = static_cast<rex::input::DeviceId>(0x4D4E4B00);

// Bounds the queue for titles that never call XamInputGetKeystroke.
constexpr size_t kMaxQueuedKeystrokes = 256;

// Bind values are a comma-separated list of alternatives, each optionally
// carrying modifier prefixes: "Q,I" or "Shift+W". A plain bind fires whatever
// modifiers are held (Shift to sprint, W to move); a held combination claims
// its key from the plain binds ("Up" stays silent while Shift+Up is held), so
// the D-pad can share the arrow keys (BindClaims).


uint8_t LiveModifiers(const bool (&key_down)[256]) {
  uint8_t mods = 0;
  if (key_down[static_cast<uint16_t>(rex::ui::VirtualKey::kShift)])
    mods |= kModShift;
  if (key_down[static_cast<uint16_t>(rex::ui::VirtualKey::kControl)])
    mods |= kModCtrl;
  if (key_down[static_cast<uint16_t>(rex::ui::VirtualKey::kMenu)])
    mods |= kModAlt;
  return mods;
}

// Strips leading modifier prefixes off 'token', advancing it to the bare key
// name and returning the mask they require.
uint8_t TakeModifiers(std::string_view& token) {
  uint8_t mods = 0;
  for (;;) {
    size_t plus = token.find('+');
    if (plus == std::string_view::npos || plus == 0) {
      break;
    }
    std::string_view head = token.substr(0, plus);
    uint8_t bit = 0;
    if (head == "Shift") {
      bit = kModShift;
    } else if (head == "Ctrl" || head == "Control") {
      bit = kModCtrl;
    } else if (head == "Alt") {
      bit = kModAlt;
    } else {
      break;
    }
    mods |= bit;
    token.remove_prefix(plus + 1);
  }
  return mods;
}

std::string_view TrimSpaces(std::string_view s) {
  while (!s.empty() && s.front() == ' ') {
    s.remove_prefix(1);
  }
  while (!s.empty() && s.back() == ' ') {
    s.remove_suffix(1);
  }
  return s;
}

// Calls fn(BindToken) for each alternative of a bind value that names a key.
template <typename Fn>
void ForEachBindToken(std::string_view rest, Fn&& fn) {
  while (!rest.empty()) {
    size_t comma = rest.find(',');
    std::string_view token = rest.substr(0, comma);
    if (comma == std::string_view::npos) {
      rest = std::string_view();
    } else {
      rest.remove_prefix(comma + 1);
    }
    token = TrimSpaces(token);
    if (token.empty()) {
      continue;
    }
    const uint8_t mods = TakeModifiers(token);
    const rex::ui::VirtualKey vk = rex::ui::ParseVirtualKey(token);
    const uint16_t key = static_cast<uint16_t>(vk);
    if (vk != rex::ui::VirtualKey::kNone && key < 256) {
      fn(BindToken{key, mods});
    }
  }

}

std::atomic<bool> mouse_look_active{true};
std::mutex raw_mouse_mutex;
float raw_mouse_dx = 0.0f;
float raw_mouse_dy = 0.0f;
double captured_mouse_x = 0., captured_mouse_y = 0.;
uint64_t captured_mouse_epoch = 0;
bool captured_mouse_active = false;

// ui::VirtualKey follows Windows VK_ numbering; the guest wants USB HID usage
// page 0x07.
uint8_t VirtualKeyToHIDUsage(rex::ui::VirtualKey vk_enum) {
  const uint32_t vk = static_cast<uint32_t>(vk_enum);

  // The runs below are contiguous in both numbering schemes.
  if (vk >= 'A' && vk <= 'Z') {
    return static_cast<uint8_t>(vk - 'A' + 0x04);
  }
  // 0 is irregular in both digit runs; handled in the switch.
  if (vk >= '1' && vk <= '9') {
    return static_cast<uint8_t>(vk - '1' + 0x1E);
  }
  if (vk >= static_cast<uint32_t>(VirtualKey::kF1) &&
      vk <= static_cast<uint32_t>(VirtualKey::kF12)) {
    return static_cast<uint8_t>(vk - static_cast<uint32_t>(VirtualKey::kF1) + 0x3A);
  }
  if (vk >= static_cast<uint32_t>(VirtualKey::kF13) &&
      vk <= static_cast<uint32_t>(VirtualKey::kF24)) {
    return static_cast<uint8_t>(vk - static_cast<uint32_t>(VirtualKey::kF13) + 0x68);
  }
  if (vk >= static_cast<uint32_t>(VirtualKey::kNumpad1) &&
      vk <= static_cast<uint32_t>(VirtualKey::kNumpad9)) {
    return static_cast<uint8_t>(vk - static_cast<uint32_t>(VirtualKey::kNumpad1) + 0x59);
  }

  switch (vk_enum) {
    case VirtualKey::kLControl:
      return 0xE0;
    case VirtualKey::kLShift:
      return 0xE1;
    case VirtualKey::kLMenu:
      return 0xE2;
    case VirtualKey::kRControl:
      return 0xE4;
    case VirtualKey::kRShift:
      return 0xE5;
    case VirtualKey::kRMenu:
      return 0xE6;
    case VirtualKey::k0:
      return 0x27;
    case VirtualKey::kReturn:
      return 0x28;
    case VirtualKey::kEscape:
      return 0x29;
    case VirtualKey::kBack:
      return 0x2A;
    case VirtualKey::kTab:
      return 0x2B;
    case VirtualKey::kSpace:
      return 0x2C;
    case VirtualKey::kOemMinus:
      return 0x2D;
    case VirtualKey::kOemPlus:
      return 0x2E;
    case VirtualKey::kOem4:
      return 0x2F;
    case VirtualKey::kOem6:
      return 0x30;
    case VirtualKey::kOem5:
      return 0x31;
    case VirtualKey::kOem1:
      return 0x33;
    case VirtualKey::kOem7:
      return 0x34;
    case VirtualKey::kOem3:
      return 0x35;
    case VirtualKey::kOemComma:
      return 0x36;
    case VirtualKey::kOemPeriod:
      return 0x37;
    case VirtualKey::kOem2:
      return 0x38;
    case VirtualKey::kCapital:
      return 0x39;
    case VirtualKey::kSnapshot:
      return 0x46;
    case VirtualKey::kScroll:
      return 0x47;
    case VirtualKey::kPause:
      return 0x48;
    case VirtualKey::kInsert:
      return 0x49;
    case VirtualKey::kHome:
      return 0x4A;
    case VirtualKey::kPrior:
      return 0x4B;
    case VirtualKey::kDelete:
      return 0x4C;
    case VirtualKey::kEnd:
      return 0x4D;
    case VirtualKey::kNext:
      return 0x4E;
    case VirtualKey::kRight:
      return 0x4F;
    case VirtualKey::kLeft:
      return 0x50;
    case VirtualKey::kDown:
      return 0x51;
    case VirtualKey::kUp:
      return 0x52;
    case VirtualKey::kNumLock:
      return 0x53;
    case VirtualKey::kDivide:
      return 0x54;
    case VirtualKey::kMultiply:
      return 0x55;
    case VirtualKey::kSubtract:
      return 0x56;
    case VirtualKey::kAdd:
      return 0x57;
    case VirtualKey::kNumpad0:
      return 0x62;
    case VirtualKey::kDecimal:
      return 0x63;
    case VirtualKey::kApps:
      return 0x65;
    default:
      return 0x00;
  }
}

// The binds by their place in MnkInputDriver::binds_.
enum BindSlot : size_t {
  kBindA,
  kBindB,
  kBindX,
  kBindY,
  kBindLeftShoulder,
  kBindRightShoulder,
  kBindLeftTrigger,
  kBindRightTrigger,
  kBindLstickPress,
  kBindRstickPress,
  kBindBack,
  kBindStart,
  kBindDpadUp,
  kBindDpadDown,
  kBindDpadLeft,
  kBindDpadRight,
  kBindLstickUp,
  kBindLstickDown,
  kBindLstickLeft,
  kBindLstickRight,
  kBindRstickUp,
  kBindRstickDown,
  kBindRstickLeft,
  kBindRstickRight,
  // The binds before it send keystrokes.
  kBindGuide,
  kBindSlots,
};

struct PadBind {
  const char* cvar;
  VirtualKey pad_key;
};

// Sticks and triggers are included: XInput reports those as directional pad
// keys, which is what menu navigation reads.
constexpr PadBind kPadBinds[kBindSlots] = {
    {"keybind_a", VirtualKey::kXInputPadA},
    {"keybind_b", VirtualKey::kXInputPadB},
    {"keybind_x", VirtualKey::kXInputPadX},
    {"keybind_y", VirtualKey::kXInputPadY},
    {"keybind_left_shoulder", VirtualKey::kXInputPadLShoulder},
    {"keybind_right_shoulder", VirtualKey::kXInputPadRShoulder},
    {"keybind_left_trigger", VirtualKey::kXInputPadLTrigger},
    {"keybind_right_trigger", VirtualKey::kXInputPadRTrigger},
    {"keybind_lstick_press", VirtualKey::kXInputPadLThumbPress},
    {"keybind_rstick_press", VirtualKey::kXInputPadRThumbPress},
    {"keybind_back", VirtualKey::kXInputPadBack},
    {"keybind_start", VirtualKey::kXInputPadStart},
    {"keybind_dpad_up", VirtualKey::kXInputPadDpadUp},
    {"keybind_dpad_down", VirtualKey::kXInputPadDpadDown},
    {"keybind_dpad_left", VirtualKey::kXInputPadDpadLeft},
    {"keybind_dpad_right", VirtualKey::kXInputPadDpadRight},
    {"keybind_lstick_up", VirtualKey::kXInputPadLThumbUp},
    {"keybind_lstick_down", VirtualKey::kXInputPadLThumbDown},
    {"keybind_lstick_left", VirtualKey::kXInputPadLThumbLeft},
    {"keybind_lstick_right", VirtualKey::kXInputPadLThumbRight},
    {"keybind_rstick_up", VirtualKey::kXInputPadRThumbUp},
    {"keybind_rstick_down", VirtualKey::kXInputPadRThumbDown},
    {"keybind_rstick_left", VirtualKey::kXInputPadRThumbLeft},
    {"keybind_rstick_right", VirtualKey::kXInputPadRThumbRight},
    {"keybind_guide", VirtualKey::kNone},
};

// Counts the changes of the binds' cvars. From 1, so a new driver reads them.
std::atomic<uint32_t> binds_version{1};

void WatchBinds() {
  static std::once_flag once;
  std::call_once(once, [] {
    for (const PadBind& bind : kPadBinds) {
      rex::cvar::RegisterChangeCallback(bind.cvar, [](std::string_view, std::string_view) {
        binds_version.fetch_add(1, std::memory_order_release);
      });
    }
  });
}

}  // namespace

void SetMouseLookActive(bool active) {
  mouse_look_active.store(active, std::memory_order_relaxed);
}

bool IsMouseLookActive() {
  return mouse_look_active.load(std::memory_order_relaxed);
}

bool ReadCapturedMouseTotals(double& x, double& y, uint64_t& epoch) {
  std::lock_guard lock(raw_mouse_mutex);
  x = captured_mouse_x; y = captured_mouse_y; epoch = captured_mouse_epoch;
  return captured_mouse_active;
}

bool ConsumeRelativeMouseMotion(float* dx, float* dy) {
  std::lock_guard lock(raw_mouse_mutex);
  if (dx) *dx = raw_mouse_dx;
  if (dy) *dy = raw_mouse_dy;
  bool moved = raw_mouse_dx != 0.0f || raw_mouse_dy != 0.0f;
  raw_mouse_dx = 0.0f;
  raw_mouse_dy = 0.0f;
  return moved;
}

MnkInputDriver::MnkInputDriver(rex::ui::Window* window, size_t window_z_order)
    : InputDriver(window, window_z_order), physical_key_held_(rex::ui::IsPhysicalKeyHeld) {
  static_assert(std::tuple_size_v<decltype(binds_)> == kBindSlots);
  WatchBinds();
}

MnkInputDriver::~MnkInputDriver() {
  // Detach handled by OnClosing / OnDestroying; if the window outlives the
  // driver, clean up here.
  DetachFromWindow();
}

X_STATUS MnkInputDriver::Setup() {
  return X_STATUS_SUCCESS;
}

void MnkInputDriver::OnWindowAvailable(rex::ui::Window* window) {
  if (window) {
    {
      std::lock_guard lock(state_mutex_);
      attached_window_ = window;
      mouse_capture_update_.emplace([this] { ApplyMouseCaptureFromUIThread(); });
      // Not captured yet: the first poll that wants the capture asks for it.
      mouse_capture_requested_.store(false, std::memory_order_relaxed);
      mouse_capture_retry_ = false;
    }
    window->AddInputListener(this, window_z_order());
    window->AddListener(this);
  }
}

void MnkInputDriver::OnClosing(rex::ui::UIEvent&) {
  DetachFromWindow();
}

void MnkInputDriver::OnDestroying(rex::ui::UIEvent&) {
  // A window destroyed without being closed first (an app tearing down while
  // the window is open) sends no OnClosing; the driver must not keep it.
  DetachFromWindow();
}

void MnkInputDriver::DetachFromWindow() {
  rex::ui::Window* window;
  {
    std::lock_guard lock(state_mutex_);
    window = attached_window_;
  }
  if (!window) {
    return;
  }
  window->app_context().CallInUIThreadSynchronous([this, window] {
    // Cancel on the UI thread. A producer may already have copied the call
    // and post it after this returns; its shared state no longer refers to us.
    {
      std::lock_guard lock(state_mutex_);
      attached_window_ = nullptr;
      if (mouse_capture_update_)
        mouse_capture_update_->CancelFromUIThread();
      mouse_capture_update_.reset();
      // Released below; a window attached later asks anew.
      mouse_capture_requested_.store(false, std::memory_order_relaxed);
      mouse_capture_retry_ = false;
    }
    ReleaseMouseCaptureFromUIThread(window);
    window->RemoveInputListener(this);
    window->RemoveListener(this);
  });
}

bool MnkInputDriver::IsEnabled() const {
  // Passthrough enables the device on its own.
  return REXCVAR_GET(mnk_mode) || REXCVAR_GET(mnk_passthrough);
}

static bool IsPassthroughEnabled() {
  return REXCVAR_GET(mnk_passthrough);
}

namespace {

// The held keys matched against every controller bind at once, so a held
// combination can claim its key from the plain binds of it (BindClaims).
class BindMatcher {
 public:
  // Modifiers from modifiers_down: a modifier tapped between two polls doesn't
  // make a held combination claim its key for a poll.
  BindMatcher(const std::array<std::string, kBindSlots>& binds, const bool (&key_down)[256],
              const bool (&modifiers_down)[256])
      : claims_(key_down, LiveModifiers(modifiers_down)) {
    for (const std::string& bind : binds) {
      ForEachBindToken(bind, [this](BindToken t) { claims_.Claim(t); });
    }
  }

  bool Pressed(const std::string& bind) const {
    bool pressed = false;
    ForEachBindToken(bind, [&](BindToken t) { pressed = pressed || claims_.Fires(t); });
    return pressed;
  }

  // The newest press among the bind's keys that fire, 0 when none does.
  uint32_t NewestPress(const std::string& bind, const uint32_t (&press_seq)[256]) const {
    uint32_t newest = 0;
    ForEachBindToken(bind, [&](BindToken t) {
      if (claims_.Fires(t)) {
        newest = std::max(newest, press_seq[t.key]);
      }
    });
    return newest;
  }

 private:
  BindClaims claims_;
};

}  // namespace

void MnkInputDriver::EnumerateDevices(std::vector<DeviceInfo>& out) {
  // Disabled means no device at all, so it never occupies a guest user slot.
  if (!IsEnabled()) {
    return;
  }
  DeviceInfo info;
  info.id = kMnkDevice;
  info.name = IsPassthroughEnabled() ? "Keyboard" : "Keyboard and Mouse";
  info.subtype =
      IsPassthroughEnabled() ? XINPUT_DEVSUBTYPE_USB_KEYBOARD : XINPUT_DEVSUBTYPE_GAMEPAD;
  info.synthetic = true;
  out.push_back(info);
}

X_RESULT MnkInputDriver::GetDeviceCapabilities(DeviceId id, uint32_t flags,
                                               X_INPUT_CAPABILITIES* out_caps) {
  if (!IsEnabled() || id != kMnkDevice) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  if (out_caps) {
    std::memset(out_caps, 0, sizeof(*out_caps));
    if (IsPassthroughEnabled()) {
      out_caps->type = XINPUT_DEVTYPE_KEYBOARD;
      out_caps->sub_type = XINPUT_DEVSUBTYPE_USB_KEYBOARD;
      return X_ERROR_SUCCESS;
    }
    out_caps->type = XINPUT_DEVTYPE_GAMEPAD;
    out_caps->sub_type = XINPUT_DEVSUBTYPE_GAMEPAD;
    out_caps->flags = 0;
    out_caps->gamepad.buttons = 0xFFFF;
    out_caps->gamepad.left_trigger = 0xFF;
    out_caps->gamepad.right_trigger = 0xFF;
    out_caps->gamepad.thumb_lx = static_cast<int16_t>(0x7FFF);
    out_caps->gamepad.thumb_ly = static_cast<int16_t>(0x7FFF);
    out_caps->gamepad.thumb_rx = static_cast<int16_t>(0x7FFF);
    out_caps->gamepad.thumb_ry = static_cast<int16_t>(0x7FFF);
    out_caps->vibration.left_motor_speed = 0xFFFF;
    out_caps->vibration.right_motor_speed = 0xFFFF;
  }
  return X_ERROR_SUCCESS;
}

X_RESULT MnkInputDriver::GetDeviceState(DeviceId id, X_INPUT_STATE* out_state) {
  return ReadDeviceState(id, out_state, false);
}

X_RESULT MnkInputDriver::GetDeviceStateForUI(DeviceId id, X_INPUT_STATE* out_state) {
  return ReadDeviceState(id, out_state, true);
}

void MnkInputDriver::DiscardPendingState() {
  std::lock_guard lock(state_mutex_);
  std::memset(key_tapped_, 0, sizeof(key_tapped_));
  std::memset(ui_key_tapped_, 0, sizeof(ui_key_tapped_));
}

X_RESULT MnkInputDriver::ReadDeviceState(DeviceId id, X_INPUT_STATE* out_state, bool for_ui) {
  if (!IsEnabled() || id != kMnkDevice) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  // Keys reach the guest through GetDeviceKeystroke only, leaving the guest
  // user free for a real controller.
  if (IsPassthroughEnabled()) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  // Mouse look is opt in. Without this gate, keyboard input alone would hide
  // and lock the cursor, breaking the ImGui overlays.
  const bool direct_mouse = rex::cvar::GetFlagInfo("pdz_direct_mouse") &&
      (rex::cvar::Query<bool>("pdz_direct_mouse") ||
       (rex::cvar::GetFlagInfo("pdz_stick_curve") &&
        rex::cvar::Query<std::string>("pdz_stick_curve") != "original") ||
       (rex::cvar::GetFlagInfo("pdz_gyro_mode") &&
        rex::cvar::Query<std::string>("pdz_gyro_mode") != "off"));
  QueueMouseCaptureUpdate(IsEnabled() && (REXCVAR_GET(mnk_mouse) || direct_mouse) && IsMouseLookActive() &&
                          has_focus_ && is_active());

  if (!is_active() || !has_focus_) {
    std::lock_guard lock(state_mutex_);
    // Keys tapped while an overlay has the input (the one closing it) are not
    // for the title.
    std::memset(key_tapped_, 0, sizeof(key_tapped_));
    std::memset(ui_key_tapped_, 0, sizeof(ui_key_tapped_));
    if (out_state) {
      std::memset(out_state, 0, sizeof(*out_state));
      out_state->packet_number = PacketNumberForLocked(out_state->gamepad);
    }
    return X_ERROR_SUCCESS;
  }

  std::lock_guard lock(state_mutex_);
  if (SyncBindsLocked()) {
    RefreshBoundKeystrokesLocked();
  }
  // A wheel notch's key held long enough and seen by a poll goes up first.
  ReleaseWheelLocked();
  ReleaseLiftedRecoveredKeysLocked();
  // A key pressed and released between two polls counts as held for one, or
  // the title never sees a quick tap.
  bool keys_seen[256];
  // Without the keys held across a focus loss (SynchronizeFocusedKeyboard):
  // they move the sticks again but press no button until pressed anew.
  bool action_keys[256];
  bool any_recovered = false;
  auto& taps = for_ui ? ui_key_tapped_ : key_tapped_;
  for (size_t i = 0; i < 256; i++) {
    keys_seen[i] = key_down_[i] || taps[i];
    action_keys[i] = keys_seen[i] && !recovered_keys_[i];
    any_recovered = any_recovered || recovered_keys_[i];
  }
  for (size_t i = 0; i < 2; i++) {
    if (wheel_release_ns_[i]) {
      wheel_polled_[i] = true;
    }
  }
  std::memset(taps, 0, sizeof(taps));
  const BindMatcher binds_held(binds_, keys_seen, key_down_);
  std::optional<BindMatcher> recovered_binds;
  if (any_recovered) {
    recovered_binds.emplace(binds_, action_keys, key_down_);
  }
  const BindMatcher& action_binds = recovered_binds ? *recovered_binds : binds_held;
  // Of two opposite stick keys the one pressed last wins, as a stick goes
  // straight from one side to the other; cancelling to the centre turned a
  // quick left-then-right into no input.
  auto stick_axis = [&](const std::string& negative, const std::string& positive) {
    const uint32_t n = binds_held.NewestPress(negative, key_press_seq_);
    const uint32_t p = binds_held.NewestPress(positive, key_press_seq_);
    return p > n ? 1.0f : (n > p ? -1.0f : 0.0f);
  };

  uint16_t buttons = 0;
  if (action_binds.Pressed(binds_[kBindA]))
    buttons |= X_INPUT_GAMEPAD_A;
  if (action_binds.Pressed(binds_[kBindB]))
    buttons |= X_INPUT_GAMEPAD_B;
  if (action_binds.Pressed(binds_[kBindX]))
    buttons |= X_INPUT_GAMEPAD_X;
  if (action_binds.Pressed(binds_[kBindY]))
    buttons |= X_INPUT_GAMEPAD_Y;
  if (action_binds.Pressed(binds_[kBindLeftShoulder]))
    buttons |= X_INPUT_GAMEPAD_LEFT_SHOULDER;
  if (action_binds.Pressed(binds_[kBindRightShoulder]))
    buttons |= X_INPUT_GAMEPAD_RIGHT_SHOULDER;
  if (action_binds.Pressed(binds_[kBindLstickPress]))
    buttons |= X_INPUT_GAMEPAD_LEFT_THUMB;
  if (action_binds.Pressed(binds_[kBindRstickPress]))
    buttons |= X_INPUT_GAMEPAD_RIGHT_THUMB;
  if (action_binds.Pressed(binds_[kBindBack]))
    buttons |= X_INPUT_GAMEPAD_BACK;
  if (action_binds.Pressed(binds_[kBindStart]))
    buttons |= X_INPUT_GAMEPAD_START;
  if (action_binds.Pressed(binds_[kBindGuide]))
    buttons |= X_INPUT_GAMEPAD_GUIDE;
  if (action_binds.Pressed(binds_[kBindDpadUp]))
    buttons |= X_INPUT_GAMEPAD_DPAD_UP;
  if (action_binds.Pressed(binds_[kBindDpadDown]))
    buttons |= X_INPUT_GAMEPAD_DPAD_DOWN;
  if (action_binds.Pressed(binds_[kBindDpadLeft]))
    buttons |= X_INPUT_GAMEPAD_DPAD_LEFT;
  if (action_binds.Pressed(binds_[kBindDpadRight]))
    buttons |= X_INPUT_GAMEPAD_DPAD_RIGHT;

  uint8_t lt = action_binds.Pressed(binds_[kBindLeftTrigger]) ? 0xFF : 0;
  uint8_t rt = action_binds.Pressed(binds_[kBindRightTrigger]) ? 0xFF : 0;

  // The game polls at its own rate (several times a frame at times), so the
  // ramp and the mouse speed go by the time between polls.
  const auto now = std::chrono::steady_clock::now();
  float dt = last_poll_.time_since_epoch().count() == 0
                 ? 0.0f
                 : std::chrono::duration<float>(now - last_poll_).count();
  last_poll_ = now;
  dt = std::clamp(dt, 0.0f, 0.1f);

  const float lx_target = stick_axis(binds_[kBindLstickLeft], binds_[kBindLstickRight]);
  const float ly_target = stick_axis(binds_[kBindLstickDown], binds_[kBindLstickUp]);
  const float ramp = static_cast<float>(REXCVAR_GET(mnk_stick_ramp));
  int32_t lx = static_cast<int32_t>(RampStickAxis(left_stick_x_, lx_target, dt, ramp) * INT16_MAX);
  int32_t ly = static_cast<int32_t>(RampStickAxis(left_stick_y_, ly_target, dt, ramp) * INT16_MAX);

  int32_t rx = static_cast<int32_t>(stick_axis(binds_[kBindRstickLeft], binds_[kBindRstickRight]) *
                                    INT16_MAX);
  int32_t ry =
      static_cast<int32_t>(stick_axis(binds_[kBindRstickDown], binds_[kBindRstickUp]) * INT16_MAX);

  // The cursor stays captured without mnk_mouse_to_stick (the title reads the
  // mouse itself); only the stick emulation is off then.
  const bool mouse_look =
      REXCVAR_GET(mnk_mouse) && !direct_mouse && REXCVAR_GET(mnk_mouse_to_stick) && IsMouseLookActive();
  const bool mouse_speed = mouse_look && REXCVAR_GET(mnk_mouse_speed);
  if (mouse_speed) {
    UpdateMouseRate(mouse_rate_x_, mouse_dx_, dt);
    UpdateMouseRate(mouse_rate_y_, mouse_dy_, dt);

    double sensitivity = REXCVAR_GET(mnk_sensitivity);
    rx += static_cast<int32_t>(double(mouse_rate_x_) * sensitivity * kMouseRateScale);
    ry += static_cast<int32_t>(double(-mouse_rate_y_) * sensitivity * kMouseRateScale);
  } else {
    mouse_rate_x_ = 0.0f;
    mouse_rate_y_ = 0.0f;
    if (mouse_look) {
      double sensitivity = REXCVAR_GET(mnk_sensitivity);
      constexpr double kBaseScale = 200.0;
      rx += static_cast<int32_t>(double(mouse_dx_) * sensitivity * kBaseScale);
      ry += static_cast<int32_t>(double(-mouse_dy_) * sensitivity * kBaseScale);
    }
  }
  // Drained unconditionally: deltas keep accumulating in OnMouseMove while the
  // mouse is off, and toggling it on would otherwise dump the whole backlog
  // into one frame as a camera snap. By speed, a poll at the same instant as
  // the last one keeps them for the next.
  if (!mouse_speed || dt > 0.0f) {
    mouse_dx_ = 0.0f;
    mouse_dy_ = 0.0f;
  }

  if (menu_navigation_callback && menu_navigation_callback()) {
    buttons = 0; lt = rt = 0; lx = ly = rx = ry = 0;
    const auto menu_pressed = [&](const char* flag) {
      // Menu bindings retain Reworked's exact modifier matching; gameplay
      // bindings above use upstream 1.8's shared-key claims (e.g. Shift+W).
      bool pressed = false;
      const auto modifiers = LiveModifiers(key_down_);
      ForEachBindToken(rex::cvar::Query<std::string>(flag), [&](BindToken t) {
        pressed = pressed || (key_down_[t.key] && BindingModifiersMatch(t.mods, modifiers, t.key));
      });
      return pressed;
    };
    if (menu_pressed("pdz_menu_up")) buttons |= X_INPUT_GAMEPAD_DPAD_UP;
    if (menu_pressed("pdz_menu_down")) buttons |= X_INPUT_GAMEPAD_DPAD_DOWN;
    if (menu_pressed("pdz_menu_left")) buttons |= X_INPUT_GAMEPAD_DPAD_LEFT;
    if (menu_pressed("pdz_menu_right")) buttons |= X_INPUT_GAMEPAD_DPAD_RIGHT;
    if (menu_pressed("pdz_menu_confirm")) buttons |= X_INPUT_GAMEPAD_A;
    if (menu_pressed("pdz_menu_cancel")) buttons |= X_INPUT_GAMEPAD_B;
    if (menu_pressed("pdz_menu_previous")) buttons |= X_INPUT_GAMEPAD_LEFT_SHOULDER;
    if (menu_pressed("pdz_menu_next")) buttons |= X_INPUT_GAMEPAD_RIGHT_SHOULDER;
    if (menu_pressed("pdz_menu_start")) buttons |= X_INPUT_GAMEPAD_START;
    if (menu_pressed("pdz_menu_back")) buttons |= X_INPUT_GAMEPAD_BACK;
  }

  auto clamp16 = [](int32_t v) -> int16_t {
    return static_cast<int16_t>(std::clamp(v, (int32_t)INT16_MIN, (int32_t)INT16_MAX));
  };

  X_INPUT_GAMEPAD gamepad = {};
  gamepad.buttons = buttons;
  gamepad.left_trigger = lt;
  gamepad.right_trigger = rt;
  gamepad.thumb_lx = clamp16(lx);
  gamepad.thumb_ly = clamp16(ly);
  gamepad.thumb_rx = clamp16(rx);
  gamepad.thumb_ry = clamp16(ry);
  const uint32_t packet_number = PacketNumberForLocked(gamepad);

  if (out_state) {
    out_state->packet_number = packet_number;
    out_state->gamepad = gamepad;
  }
  return X_ERROR_SUCCESS;
}

uint32_t MnkInputDriver::PacketNumberForLocked(const X_INPUT_GAMEPAD& gamepad) {
  // Titles compare packet numbers to tell whether the state changed.
  if (std::memcmp(&gamepad, &last_gamepad_, sizeof(last_gamepad_)) != 0) {
    last_gamepad_ = gamepad;
    ++packet_number_;
  }
  return packet_number_;
}

X_RESULT MnkInputDriver::SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration) {
  if (!IsEnabled() || id != kMnkDevice) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  return X_ERROR_SUCCESS;
}

X_RESULT MnkInputDriver::GetDeviceKeystroke(DeviceId id, uint32_t flags,
                                            X_INPUT_KEYSTROKE* out_keystroke) {
  if (!IsEnabled() || id != kMnkDevice) {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  std::lock_guard lock(state_mutex_);
  // A release reaches the title only for a press it received, and repeats of a
  // press it didn't receive aren't a new press.
  X_INPUT_KEYSTROKE ks;
  for (;;) {
    if (keystroke_queue_.empty()) {
      return X_ERROR_EMPTY;
    }
    ks = keystroke_queue_.front();
    keystroke_queue_.pop();
    const uint16_t vk = ks.virtual_key;
    const uint16_t flags = ks.flags;
    if (flags & X_INPUT_KEYSTROKE_KEYUP) {
      if (delivered_.erase(vk)) {
        break;
      }
    } else if (flags & X_INPUT_KEYSTROKE_REPEAT) {
      if (delivered_.count(vk)) {
        break;
      }
    } else {
      delivered_.insert(vk);
      break;
    }
  }
  if (out_keystroke) {
    *out_keystroke = ks;
  }
  return X_ERROR_SUCCESS;
}

void MnkInputDriver::DiscardKeystrokes() {
  std::lock_guard lock(state_mutex_);
  // Releases of presses the title received are kept so they still pair.
  std::queue<X_INPUT_KEYSTROKE> releases;
  for (; !keystroke_queue_.empty(); keystroke_queue_.pop()) {
    const X_INPUT_KEYSTROKE& ks = keystroke_queue_.front();
    if ((ks.flags & X_INPUT_KEYSTROKE_KEYUP) && delivered_.count(ks.virtual_key)) {
      releases.push(ks);
    }
  }
  keystroke_queue_.swap(releases);
}

void MnkInputDriver::EnqueueKeystroke(uint16_t vk_pad, bool down) {
  X_INPUT_KEYSTROKE ks = {};
  ks.virtual_key = vk_pad;
  ks.unicode = 0;
  ks.flags = down ? X_INPUT_KEYSTROKE_KEYDOWN : X_INPUT_KEYSTROKE_KEYUP;
  // InputSystem stamps the guest user this device is assigned to.
  ks.user_index = 0;
  ks.hid_code = 0;
  PushKeystroke(ks);
}

void MnkInputDriver::PushKeystroke(const X_INPUT_KEYSTROKE& ks) {
  if (keystroke_queue_.size() >= kMaxQueuedKeystrokes) {
    keystroke_queue_.pop();
  }
  keystroke_queue_.push(ks);
}

void MnkInputDriver::EnqueueRawKeystroke(const rex::ui::KeyEvent& e, bool down) {
  X_INPUT_KEYSTROKE ks = {};
  ks.virtual_key = static_cast<uint16_t>(e.virtual_key());
  ks.unicode = 0;
  ks.user_index = 0;
  ks.hid_code = VirtualKeyToHIDUsage(e.side_key());

  uint16_t flags = down ? X_INPUT_KEYSTROKE_KEYDOWN : X_INPUT_KEYSTROKE_KEYUP;
  // Already down, so this is the OS auto-repeat.
  if (down && e.prev_state()) {
    flags |= X_INPUT_KEYSTROKE_REPEAT;
  }
  if (e.is_shift_pressed()) {
    flags |= X_INPUT_KEYSTROKE_SHIFT;
  }
  if (e.is_ctrl_pressed()) {
    flags |= X_INPUT_KEYSTROKE_CTRL;
  }
  if (e.is_alt_pressed()) {
    flags |= X_INPUT_KEYSTROKE_ALT;
  }
  ks.flags = flags;
  PushKeystroke(ks);
}

void MnkInputDriver::RefreshBoundKeystrokesLocked(bool emit_events) {
  // Keys held across a focus loss send no keystroke until pressed anew (a
  // menu must not take them as a press).
  bool action_keys[256];
  for (size_t i = 0; i < 256; ++i) {
    action_keys[i] = key_down_[i] && !recovered_keys_[i];
  }
  const BindMatcher binds_held(binds_, action_keys, key_down_);
  uint32_t pressed = 0;
  for (size_t i = 0; i < kBindGuide; i++) {
    if (binds_held.Pressed(binds_[i])) {
      pressed |= uint32_t(1) << i;
    }
  }

  // The whole table is diffed rather than the key that moved: binds carry
  // modifiers, so Shift alone can flip several of them at once.
  const uint32_t changed = pressed ^ bound_pressed_;
  bound_pressed_ = pressed;
  if (!changed || !emit_events) {
    return;
  }
  for (size_t i = 0; i < kBindGuide; i++) {
    const uint32_t bit = uint32_t(1) << i;
    if (changed & bit) {
      EnqueueKeystroke(static_cast<uint16_t>(kPadBinds[i].pad_key), (pressed & bit) != 0);
    }
  }
}

void MnkInputDriver::QueueMouseCaptureUpdate(bool should_capture) {
  rex::ui::WindowedAppContext* app_context = nullptr;
  std::optional<rex::ui::DeferredCall> call;
  {
    std::lock_guard lock(state_mutex_);
    // Nothing is recorded without a window: the first poll after it is
    // attached asks for the capture.
    if (!attached_window_ || !mouse_capture_update_) {
      return;
    }
    // The focus is read under the lock, where OnLostFocus withdraws the
    // request: a poll that saw the focus before its loss cannot renew the
    // request after it.
    should_capture = should_capture && has_focus_;
    // The guest polls up to thousands of times a second. Only a change (or a
    // post the UI loop refused) needs the UI thread: posting for every poll
    // kept the UI loop busy with callbacks that changed nothing.
    const bool changed =
        mouse_capture_requested_.exchange(should_capture, std::memory_order_relaxed) !=
        should_capture;
    if (!changed && !mouse_capture_retry_) {
      return;
    }
    mouse_capture_retry_ = false;
    // The app context outlives the window, including during detach.
    app_context = &attached_window_->app_context();
    call = mouse_capture_update_;
  }
  // Posting enters SDL's event lock. Never hold state_mutex_ here: a UI
  // event may already hold the SDL lock while waiting for state_mutex_.
  const bool posted = call->Queue([app_context](std::function<void()> callback) {
    return app_context->CallInUIThreadDeferred(std::move(callback));
  });
  if (!posted) {
    // The request stays recorded; the next poll posts it again.
    std::lock_guard lock(state_mutex_);
    mouse_capture_retry_ = true;
  }
}

void MnkInputDriver::ApplyMouseCaptureFromUIThread() {
  rex::ui::Window* window = attached_window_;
  if (!window) {
    return;
  }
  // A request posted just before a focus loss is not applied after it.
  bool should_capture = mouse_capture_requested_.load(std::memory_order_relaxed) && has_focus_;
  if (should_capture == mouse_captured_) {
    return;
  }
  if (!should_capture) {
    ReleaseMouseCaptureFromUIThread(window);
    return;
  }
  mouse_captured_ = true;
  precapture_cursor_visibility_ = window->GetCursorVisibility();
  window->SetCursorVisibility(rex::ui::Window::CursorVisibility::kHidden);
  window->CaptureMouse();
  relative_mouse_mode_ = window->SetRelativeMouseMode(true);
  if (!relative_mouse_mode_) {
    REXLOG_WARN("Pointer lock unavailable, mouse look falls back to recentering the cursor");
  }
  // Reset deltas to avoid a spike on capture start
  std::lock_guard lock(state_mutex_);
  mouse_dx_ = 0.0f;
  mouse_dy_ = 0.0f;
  std::lock_guard raw_lock(raw_mouse_mutex);
  captured_mouse_active = true;
  raw_mouse_dx = raw_mouse_dy = 0.0f;
  ++captured_mouse_epoch;
}

void MnkInputDriver::ReleaseMouseCaptureFromUIThread(rex::ui::Window* window) {
  if (!mouse_captured_) {
    return;
  }
  mouse_captured_ = false;
  {
    std::lock_guard raw_lock(raw_mouse_mutex);
    captured_mouse_active = false;
    raw_mouse_dx = raw_mouse_dy = 0.0f;
    ++captured_mouse_epoch;
  }
  window->SetCursorVisibility(precapture_cursor_visibility_);
  window->SetRelativeMouseMode(false);
  relative_mouse_mode_ = false;
  window->ReleaseMouse();
}

void MnkInputDriver::RecenterCursorFromUIThread(int32_t x, int32_t y) {
  rex::ui::Window* window = attached_window_;
  if (!window) {
    return;
  }
  int32_t width = int32_t(window->GetActualPhysicalWidth());
  int32_t height = int32_t(window->GetActualPhysicalHeight());
  if (width <= 0 || height <= 0) {
    return;
  }
  // Only once the pointer has drifted well off the middle, to keep warps rare.
  if (std::abs(x - width / 2) < width / 4 && std::abs(y - height / 2) < height / 4) {
    return;
  }
  int32_t center_x = 0;
  int32_t center_y = 0;
  if (window->WarpMouseToCenter(center_x, center_y)) {
    prev_mouse_x_ = center_x;
    prev_mouse_y_ = center_y;
  }
}

bool MnkInputDriver::SyncBindsLocked() {
  const uint32_t version = binds_version.load(std::memory_order_acquire);
  if (version == binds_version_) {
    return false;
  }
  const bool first = binds_version_ == 0;
  // Before the reads: a change during them counts as a new one.
  binds_version_ = version;
  bool changed = false;
  for (size_t i = 0; i < kBindSlots; i++) {
    std::string value = rex::cvar::GetFlagByName(kPadBinds[i].cvar);
    if (value != binds_[i]) {
      binds_[i] = std::move(value);
      changed = true;
    }
  }
  if (!changed || first) {
    return changed;
  }
  // The key that confirmed the change is likely still down: it must not press
  // its new button.
  for (size_t i = 0; i < 256; i++) {
    recovered_keys_[i] = recovered_keys_[i] || key_down_[i];
  }
  std::memset(key_tapped_, 0, sizeof(key_tapped_));
  std::memset(ui_key_tapped_, 0, sizeof(ui_key_tapped_));
  return true;
}

void MnkInputDriver::SetKeyState(uint16_t vk, bool down) {
  // Before the key moves, so a press after a change of the binds is a new one.
  SyncBindsLocked();
  SetKeyLevel(vk, down);
  const auto generic =
      static_cast<uint16_t>(rex::ui::GenericModifierKey(static_cast<VirtualKey>(vk)));
  if (generic != vk) {
    // The two sides are an even code and the next one.
    SetKeyLevel(generic, key_down_[vk] || key_down_[vk ^ 1]);
  }
}

void MnkInputDriver::SetKeyLevel(uint16_t vk, bool down) {
  if (vk < 256) {
    if (!down) {
      // Released: a press from now on is a real one.
      recovered_keys_[vk] = false;
    }
    // Auto-repeat neither taps nor reorders.
    if (down && !key_down_[vk]) {
      key_tapped_[vk] = true;
      ui_key_tapped_[vk] = true;
      key_press_seq_[vk] = ++press_seq_;
    }
    key_down_[vk] = down;
  }
}

void MnkInputDriver::OnKeyDown(rex::ui::KeyEvent& e) {
  if (!IsEnabled() || !has_focus_)
    return;
  std::lock_guard lock(state_mutex_);
  if (IsPassthroughEnabled()) {
    raw_keys_down_.insert(static_cast<uint16_t>(e.side_key()));
    EnqueueRawKeystroke(e, true);
    return;
  }
  uint16_t vk = static_cast<uint16_t>(e.side_key());
  SetKeyState(vk, true);
  RefreshBoundKeystrokesLocked();
}

void MnkInputDriver::OnKeyUp(rex::ui::KeyEvent& e) {
  if (!IsEnabled())
    return;
  std::lock_guard lock(state_mutex_);
  if (IsPassthroughEnabled()) {
    raw_keys_down_.erase(static_cast<uint16_t>(e.side_key()));
    EnqueueRawKeystroke(e, false);
    return;
  }
  uint16_t vk = static_cast<uint16_t>(e.side_key());
  SetKeyState(vk, false);
  RefreshBoundKeystrokesLocked();
}

void MnkInputDriver::OnKeyChar(rex::ui::KeyEvent& e) {
  if (!IsEnabled() || !IsPassthroughEnabled())
    return;
  // WM_CHAR convention: the codepoint arrives after its key-down, so it is
  // attached to the keystroke already queued for that key.
  std::lock_guard lock(state_mutex_);
  if (keystroke_queue_.empty()) {
    return;
  }
  X_INPUT_KEYSTROKE& last = keystroke_queue_.back();
  const uint16_t flags = last.flags;
  if (!(flags & X_INPUT_KEYSTROKE_KEYDOWN) || last.unicode != 0) {
    return;
  }
  last.unicode = static_cast<uint16_t>(e.virtual_key());
  last.flags = static_cast<uint16_t>(flags | X_INPUT_KEYSTROKE_VALIDUNICODE);
}

void MnkInputDriver::OnMouseDown(rex::ui::MouseEvent& e) {
  if (!IsEnabled() || !has_focus_)
    return;
  std::lock_guard lock(state_mutex_);
  switch (e.button()) {
    case rex::ui::MouseEvent::Button::kLeft:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kLButton), true);
      break;
    case rex::ui::MouseEvent::Button::kRight:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kRButton), true);
      break;
    case rex::ui::MouseEvent::Button::kMiddle:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kMButton), true);
      break;
    case rex::ui::MouseEvent::Button::kX1:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kXButton1), true);
      break;
    case rex::ui::MouseEvent::Button::kX2:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kXButton2), true);
      break;
    default:
      break;
  }
  RefreshBoundKeystrokesLocked();
}

void MnkInputDriver::OnMouseUp(rex::ui::MouseEvent& e) {
  if (!IsEnabled())
    return;
  std::lock_guard lock(state_mutex_);
  switch (e.button()) {
    case rex::ui::MouseEvent::Button::kLeft:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kLButton), false);
      break;
    case rex::ui::MouseEvent::Button::kRight:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kRButton), false);
      break;
    case rex::ui::MouseEvent::Button::kMiddle:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kMButton), false);
      break;
    case rex::ui::MouseEvent::Button::kX1:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kXButton1), false);
      break;
    case rex::ui::MouseEvent::Button::kX2:
      SetKeyState(static_cast<uint16_t>(VirtualKey::kXButton2), false);
      break;
    default:
      break;
  }
  RefreshBoundKeystrokesLocked();
}

void MnkInputDriver::OnMouseMove(rex::ui::MouseEvent& e) {
  if (!IsEnabled() || !has_focus_)
    return;
  int32_t x = e.x();
  int32_t y = e.y();
  {
    std::lock_guard lock(state_mutex_);
    if (relative_mouse_mode_) {
      // The pointer is locked, so the absolute position no longer moves.
      mouse_dx_ += e.dx();
      mouse_dy_ += e.dy();
      std::lock_guard raw_lock(raw_mouse_mutex);
      raw_mouse_dx += e.dx();
      raw_mouse_dy += e.dy();
      if (mouse_captured_) {
        captured_mouse_x += e.dx(); captured_mouse_y += e.dy();
      }
    } else {
      mouse_dx_ += float(x - prev_mouse_x_);
      mouse_dy_ += float(y - prev_mouse_y_);
      std::lock_guard raw_lock(raw_mouse_mutex);
      raw_mouse_dx += float(x - prev_mouse_x_);
      raw_mouse_dy += float(y - prev_mouse_y_);
      if (mouse_captured_) {
        captured_mouse_x += x - prev_mouse_x_;
        captured_mouse_y += y - prev_mouse_y_;
      }
    }
  }
  prev_mouse_x_ = x;
  prev_mouse_y_ = y;
  // Without a pointer lock the cursor still has to be kept off the edges.
  if (mouse_captured_ && !relative_mouse_mode_) {
    RecenterCursorFromUIThread(x, y);
  }
}

namespace {

// The wheel's keys (keybinds.cpp: WheelUp, WheelDown) and how long a notch
// holds one at least.
constexpr uint16_t kVkWheel[2] = {0x0E, 0x0F};
constexpr int64_t kWheelPressNs = 80'000'000;

int64_t SteadyNowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

}  // namespace

void MnkInputDriver::ReleaseWheelLocked() {
  const int64_t now = SteadyNowNs();
  bool released = false;
  for (size_t i = 0; i < 2; i++) {
    if (wheel_release_ns_[i] && wheel_polled_[i] && now >= wheel_release_ns_[i]) {
      wheel_release_ns_[i] = 0;
      wheel_polled_[i] = false;
      SetKeyState(kVkWheel[i], false);
      released = true;
    }
  }
  if (released) {
    RefreshBoundKeystrokesLocked();
  }
}

void MnkInputDriver::OnMouseWheel(rex::ui::MouseEvent& e) {
  if (!IsEnabled() || !has_focus_ || !e.scroll_y()) {
    return;
  }
  std::lock_guard lock(state_mutex_);
  if (IsPassthroughEnabled()) {
    return;
  }
  // Up (away from the user) is positive.
  const size_t i = e.scroll_y() > 0 ? 0 : 1;
  SetKeyState(kVkWheel[i], true);
  // Another notch while held extends the press (one press for a quick turn).
  wheel_release_ns_[i] = SteadyNowNs() + kWheelPressNs;
  wheel_polled_[i] = false;
  RefreshBoundKeystrokesLocked();
}

void MnkInputDriver::OnLostFocus(rex::ui::UISetupEvent&) {
  has_focus_ = false;
  {
    std::lock_guard lock(state_mutex_);
    // Withdraw the request too, or an update queued before the focus loss
    // grabs the cursor straight back. Under the lock: a poll then either ran
    // before (and is overridden) or sees the focus lost.
    mouse_capture_requested_.store(false, std::memory_order_relaxed);
    mouse_capture_retry_ = false;
    std::memset(key_down_, 0, sizeof(key_down_));
    std::memset(key_tapped_, 0, sizeof(key_tapped_));
    std::memset(ui_key_tapped_, 0, sizeof(ui_key_tapped_));
    std::memset(recovered_keys_, 0, sizeof(recovered_keys_));
    std::memset(wheel_release_ns_, 0, sizeof(wheel_release_ns_));
    std::memset(wheel_polled_, 0, sizeof(wheel_polled_));
    // Releases landing on another window never arrive here as key-ups.
    RefreshBoundKeystrokesLocked();
    for (uint16_t vk : raw_keys_down_) {
      X_INPUT_KEYSTROKE ks = {};
      ks.virtual_key =
          static_cast<uint16_t>(rex::ui::GenericModifierKey(static_cast<VirtualKey>(vk)));
      ks.flags = X_INPUT_KEYSTROKE_KEYUP;
      ks.hid_code = VirtualKeyToHIDUsage(static_cast<VirtualKey>(vk));
      PushKeystroke(ks);
    }
    raw_keys_down_.clear();
    mouse_dx_ = 0.0f;
    mouse_dy_ = 0.0f;
  }
  if (attached_window_) {
    ReleaseMouseCaptureFromUIThread(attached_window_);
  }
}

void MnkInputDriver::OnGotFocus(rex::ui::UISetupEvent&) {
  // The keys still held from before the loss (SDL released them all then and
  // does not press them again): a held movement key moves on at once instead
  // of after the key repeat's delay, and the repeat, arriving as a fresh
  // press, does not trigger the key's button.
  bool physical[256] = {};
  if (IsEnabled() && !IsPassthroughEnabled() && attached_window_ &&
      rex::ui::QueryFocusedPhysicalKeyboard(*attached_window_, physical)) {
    SynchronizeFocusedKeyboard(physical);
  }
  has_focus_ = true;
}

void MnkInputDriver::ReleaseLiftedRecoveredKeysLocked() {
  // SDL may never send their releases (rex::ui::IsPhysicalKeyHeld): a key
  // held across the loss and let go before any key repeat stayed down.
  bool released = false;
  for (uint16_t vk = 0; vk < 256; ++vk) {
    if (recovered_keys_[vk] && !(physical_key_held_ && physical_key_held_(vk))) {
      recovered_keys_[vk] = false;
      key_down_[vk] = false;
      released = true;
    }
  }
  if (released) {
    // Nothing was sent for them; this keeps the binds' state in step.
    RefreshBoundKeystrokesLocked();
  }
}

void MnkInputDriver::SynchronizeFocusedKeyboard(const bool (&physical)[256]) {
  std::lock_guard lock(state_mutex_);
  SyncBindsLocked();
  RestoreKeyboardLevels(physical, key_down_, key_tapped_, key_press_seq_, press_seq_);
  std::memset(ui_key_tapped_, 0, sizeof(ui_key_tapped_));
  std::copy(std::begin(key_down_), std::end(key_down_), std::begin(recovered_keys_));
  // The sticks only: buttons (polled) and keystrokes (menus) wait for a new
  // press after the recovered key's release.
  RefreshBoundKeystrokesLocked(false);
}

}  // namespace rex::input::mnk
