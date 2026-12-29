#pragma once
#include "pdz_input_math.h"
#include "pdz_overlay_controller.h"
#include <toml++/toml.hpp>
void PDZ_RegisterGyroBinding();
void PDZ_InitializeInput();
void PDZ_ShutdownInput();
pdz::ui::OverlayPad PDZ_OverlayController();
bool PDZ_ConsumeOverlayToggle();
void PDZ_SetOverlayControllerCapture(bool captured);
bool PDZ_BindingCaptureActive();
bool PDZ_GameMenuActive();
enum class PDZ_InputPage { KeyboardMouse, Controller, Menus, Gyro };
void PDZ_DrawInputTab(bool& changed, PDZ_InputPage page);
void PDZ_SaveInputSettings(toml::table& values);
void PDZ_DefaultPresetBindings(toml::table& values);
pdz::input::Point PDZ_ControllerTurn(bool aiming, bool allowed=true);
double PDZ_ControllerTurnSeconds();
pdz::input::Point PDZ_GyroTurn(bool aiming, bool allowed=true);
