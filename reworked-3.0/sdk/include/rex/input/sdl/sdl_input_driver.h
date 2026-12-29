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

#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <vector>
#include <deque>

#include <rex/input/input_driver.h>
#include <rex/input/button_tap_latch.h>

#include <SDL3/SDL.h>

#define HID_SDL_THUMB_THRES 0x4E00
#define HID_SDL_TRIGG_THRES 0x1F
#define HID_SDL_REPEAT_DELAY 400
#define HID_SDL_REPEAT_RATE 100

namespace rex::input::sdl {

class SDLInputDriver final : public InputDriver, public rex::ui::WindowListener {
 public:
  explicit SDLInputDriver(rex::ui::Window* window, size_t window_z_order);
  ~SDLInputDriver() override;

  X_STATUS Setup() override;

  void EnumerateDevices(std::vector<DeviceInfo>& out) override;
  X_RESULT GetDeviceState(DeviceId id, X_INPUT_STATE* out_state) override;
  X_RESULT GetDeviceStateForUI(DeviceId id, X_INPUT_STATE* out_state) override;
  void DiscardPendingState() override;
  X_RESULT GetDeviceCapabilities(DeviceId id, uint32_t flags,
                                 X_INPUT_CAPABILITIES* out_caps) override;
  X_RESULT SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration) override;
  void StopVibrationForExit() override;
  X_RESULT GetDeviceKeystroke(DeviceId id, uint32_t flags,
                              X_INPUT_KEYSTROKE* out_keystroke) override;
  void OnWindowAvailable(rex::ui::Window* window) override;
  bool GetDeviceMotion(DeviceId id, MotionSample& out) override;
  void GetDeviceMotionSamples(DeviceId id,uint64_t after,std::vector<MotionSample>& out) override;
  uint64_t GetDeviceExtraButtons(DeviceId id) override;
  NativeInputCapabilities GetDeviceNativeCapabilities(DeviceId id) override;

 private:
  enum class RepeatState {
    Idle,       // no buttons pressed or repeating has ended
    Waiting,    // a button is held and the delay is awaited
    Repeating,  // actively repeating at a rate
  };
  struct KeystrokeState {
    uint64_t buttons;
    RepeatState repeat_state;
    // the button number that was pressed last:
    uint8_t repeat_butt_idx;
    // the last time (ms) a down (and/or repeat) event for that button was send:
    uint32_t repeat_time;
  };

  struct ControllerState {
    SDL_Gamepad* sdl;
    X_INPUT_CAPABILITIES caps;
    X_INPUT_STATE state;
    bool state_changed;
    bool is_active;
    DeviceId id;
    MotionSample motion;
    std::deque<MotionSample> motion_samples;
    uint64_t extra_buttons = 0;
    // Per pad rather than per guest user, so it survives reassignment.
    KeystrokeState keystroke;
    ButtonTapLatch taps;
    uint16_t last_guest_buttons = 0;
  };

  X_RESULT ReadDeviceState(DeviceId id, X_INPUT_STATE* out_state, bool for_ui);

  // WindowListener
  void OnClosing(rex::ui::UIEvent& e) override;
  void OnDestroying(rex::ui::UIEvent& e) override;
  void OnLostFocus(rex::ui::UISetupEvent& e) override;
  void OnGotFocus(rex::ui::UISetupEvent& e) override;

  // Stops listening to the window and to SDL's events and closes the pads. A title that quits by
  // itself destroys the input drivers before the window, and the window without closing it.
  void DetachFromWindow();
  static bool EventWatch(void* userdata, SDL_Event* event);
  void HandleEvent(const SDL_Event& event);
  std::unique_lock<std::mutex> DrainAndLock();
  void ProcessEventLocked(const SDL_Event& event);
  void OnJoystickDeviceAddedLocked(const SDL_Event& event);
  void OnControllerDeviceAddedLocked(const SDL_Event& event);
  void OnControllerDeviceOpenedLocked(SDL_Gamepad* controller);
  void OnControllerDeviceRemovedLocked(const SDL_Event& event);
  void OnControllerDeviceAxisMotionLocked(const SDL_Event& event);
  void OnControllerDeviceButtonChangedLocked(const SDL_Event& event);

  inline uint64_t AnalogToKeyfield(const X_INPUT_GAMEPAD& gamepad) const;
  std::optional<size_t> GetControllerIndexFromInstanceID(SDL_JoystickID instance_id);
  ControllerState* FindController(DeviceId id);
  DeviceId AllocateDeviceId();
  bool TestSDLVersion() const;
  void UpdateXCapabilities(ControllerState& state);
  void QueueControllerUpdate();

  // Opening, rumbling and closing a pad can block for a long time (a DualSense
  // over Bluetooth), so they run here, away from guest threads and from
  // controllers_mutex_. The worker never takes controllers_mutex_ and holds no
  // lock while it calls SDL.
  struct RumbleRequest {
    uint16_t left = 0;
    uint16_t right = 0;
  };
  void StartHidWorker();
  void StopHidWorker();
  void HidWorkerMain();


  std::atomic<uint64_t> motion_focus_floor_{0};
  rex::ui::Window* attached_window_ = nullptr;
  bool sdl_events_initialized_;
  bool SDL_Gamepad_initialized_;
  std::atomic<int> sdl_events_unflushed_;
  std::atomic<bool> sdl_pumpevents_queued_;
  // Appended in connection order, never re-sorted, and unbounded: the
  // assignment decides how many the guest sees.
  std::vector<ControllerState> controllers_;
  std::mutex controllers_mutex_;
  std::mutex event_queue_mutex_;
  std::vector<SDL_Event> pending_events_;
  std::vector<SDL_Gamepad*> opened_gamepads_;  // Guarded by event_queue_mutex_.
  std::thread hid_worker_;
  std::mutex hid_mutex_;
  std::condition_variable hid_cv_;
  bool hid_worker_stop_ = false;
  bool hid_exit_requested_ = false;
  bool hid_exit_done_ = false;
  std::vector<SDL_JoystickID> hid_open_queue_;
  std::unordered_map<SDL_JoystickID, RumbleRequest> hid_rumble_;  // Latest of each pad.
  std::vector<SDL_Gamepad*> hid_close_queue_;
  // Never rewound, so a handle held past a disconnect resolves to nothing.
  uint64_t next_device_id_ = 1;
};

}  // namespace rex::input::sdl
