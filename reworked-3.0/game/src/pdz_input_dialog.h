#pragma once
namespace rex::ui { class ImGuiDrawer; }
namespace pdz::input_ui {
void Init(rex::ui::ImGuiDrawer* drawer);
bool IsOpen();
void Toggle();
void Shutdown();
}
