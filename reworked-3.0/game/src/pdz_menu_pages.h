#pragma once
#include <array>
namespace pdz::ui {
inline constexpr std::array<const char*,12> SettingsPages={"Presets","Movement","Weapons","Aiming","HUD","Display","Mouse/keys","Controller","Gyro","Menus","Experimental","System"};
inline constexpr int SettingsPageCount=int(SettingsPages.size());
inline constexpr int NextSettingsPage(int page,int direction){return (page+direction+SettingsPageCount)%SettingsPageCount;}
}
