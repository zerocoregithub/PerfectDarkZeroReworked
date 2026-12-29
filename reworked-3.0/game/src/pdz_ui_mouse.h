#pragma once
#include <rex/runtime.h>
#include <rex/input/input_system.h>
#include <rex/ui/window.h>
namespace pdz {
// Use the native SDK's UI ownership, not a permanent ImGui window scanner.
inline bool UiMouseCaptured() {
 auto* rt=rex::Runtime::instance();
 if(!rt) return true;
 auto* input=dynamic_cast<rex::input::InputSystem*>(rt->input_system());
 return !input || !input->IsGameInputActive() ||
        !rt->display_window() || !rt->display_window()->HasFocus();
}
}
