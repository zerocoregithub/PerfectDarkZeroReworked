#include "../pdz_fov_math.h"
#include "model.h"

#include <algorithm>
#include <cmath>
#include <fmt/format.h>

namespace pc_settings
{
  std::string Unquote(const std::string &value)
  {
    try { return toml::parse("value = " + value)["value"].value_or(value); }
    catch (const toml::parse_error &) { return value; }
  }

  namespace
  {
    bool Include(const Row &row)
    {
      if (row.page == "Reworked" || row.page == "Controller" || row.page == "Gyro") return true;
      if (row.page == "Game" || row.kind == RowKind::kKeybind) return true;
      if (row.key == "user_language") return true;
      if (row.page == "Controls")
        return row.key != "input_backend" && row.action.empty();
      if (row.page == "Display") return row.key != "monitor";
      if (row.page != "Graphics") return false;
      static const char *keys[] = {"native_resolution_scale", "native_temporal_upscaler",
          "native_scene_upscale", "native_fsr_sharpness", "native_frame_generation",
          "present_effect", "present_fsr_sharpness_reduction", "present_cas_additional_sharpness",
          "swap_post_effect", "anisotropic_override", "pdz_disable_motion_blur",
          "pdz_disable_depth_of_field", "pdz_far_lighting", "pdz_light_draw_distance"};
      return std::ranges::any_of(keys, [&](const char *key) { return row.key == key; });
    }

    void Bindings(std::vector<Row> &rows)
    {
      const std::pair<const char *, const char *> keys[] = {
          {"a", "A / Interact"}, {"b", "B / Back"}, {"x", "X"}, {"y", "Y"},
          {"left_trigger", "Left trigger"}, {"right_trigger", "Right trigger"},
          {"left_shoulder", "Left shoulder"}, {"right_shoulder", "Right shoulder"},
          {"lstick_up", "Move forward"}, {"lstick_down", "Move backward"},
          {"lstick_left", "Move left"}, {"lstick_right", "Move right"},
          {"lstick_press", "Left stick click"}, {"rstick_up", "Look up"},
          {"rstick_down", "Look down"}, {"rstick_left", "Look left"},
          {"rstick_right", "Look right"}, {"rstick_press", "Right stick click"},
          {"dpad_up", "D-pad up"}, {"dpad_down", "D-pad down"},
          {"dpad_left", "D-pad left"}, {"dpad_right", "D-pad right"},
          {"back", "Back / Scoreboard"}, {"start", "Start / Pause"}, {"guide", "Guide"}};
      for (auto [key, label] : keys)
      {
        Row row;
        row.key = std::string("keybind_") + key;
        row.label = label;
        row.page = "Bindings";
        row.file = "mapping";
        row.kind = RowKind::kKeybind;
        row.help = "Keyboard and mouse assignments. Replace, add a key, or clear this action.";
        rows.push_back(std::move(row));
      }
    }
  }

  std::vector<Row> Catalog(const std::filesystem::path &schema, const Capabilities &caps,
                           std::string &error)
  {
    rex::launcher::Manifest manifest;
    if (!rex::launcher::LoadManifest(schema, manifest, error)) return {};
    std::vector<Row> rows;
    for (auto row : manifest.rows)
    {
      if (!Include(row) || row.key.empty()) continue;
      if (row.page == "Reworked")
      {
        const auto &k = row.key;
        if (k.starts_with("pdz_crosshair_") || k.starts_with("pdz_ads_reticle_") ||
            k == "pdz_custom_reticle" || k == "pdz_custom_ads_reticle" || k == "pdz_hide_original_crosshair")
          row.page = "Cursor";
        else if (k.starts_with("pdz_health_") || k.starts_with("pdz_ammo_") || k.starts_with("pdz_hide_") ||
                 k == "pdz_custom_hud" || k == "pdz_custom_scope" || k == "pdz_auto_hide_updates" || k == "pdz_classic_hud_hide_objective")
          row.page = "HUD";
        else if (k=="pdz_reworked_preset" || k=="pdz_large_menu") {}
        else if (k.starts_with("pdz_tp_") || k.starts_with("pdz_viewmodel") || k=="pdz_wall_marker" || k=="pdz_weapon_bob_amount" || k=="pdz_cover_follow") row.page="Camera";
        else if (k.find("threat")!=std::string::npos || k=="pdz_simplified_weapons" || k=="pdz_p9p_support" || k.starts_with("pdz_grade_") || k.starts_with("pdz_hdr_")) row.page="Visuals";
        else if (k.find("aim")!=std::string::npos || k.find("sway")!=std::string::npos || k.find("zoom")!=std::string::npos || k=="pdz_close_gain" || k=="pdz_assist_area") row.page="Aiming";
        else row.page="Gameplay";
      }
      if (row.page == "Controller")
      {
        if (row.key == "pdz_controller_remap" || row.key.starts_with("pdz_pad_")) row.page = "Gamepad";
        else if (row.key == "pdz_controller_menu_remap" || row.key.starts_with("pdz_menu_pad_")) row.page = "MenuPad";
        else if (row.key.starts_with("pdz_extra_")) row.page = "Extras";
      }
      if (row.key == "user_language") row.page = "Game";
      // The guest video mode and the camera's aspect are set at start.
      if (row.key == "resolution" || row.key == "display_aspect") row.restart = true;
      if (row.kind == RowKind::kKeybind) row.page = "Bindings";
      if (row.source == "display_modes") row.choices = caps.resolutions;
      if (row.kind == RowKind::kToggle)
        row.choices = {{"false", row.invert ? "On" : "Off", ""},
                       {"true", row.invert ? "Off" : "On", ""}};
      if (row.key == "pdz_fov") {
        row.label="Horizontal FOV";
        row.help="Horizontal degrees at 16:9. The original is about 89.2. The launcher stores vertical degrees.";
        // Retain original vertical values, including the exact reset value.
        for(int v=40;v<=120;++v)
          row.choices.push_back({std::to_string(v),fmt::format("{:.1f}", pdz::fov::Horizontal(v)), ""});
      }
      else if (row.kind == RowKind::kSlider && row.step > 0)
      {
        for (int i = 0, count = std::min(1000, int(std::round((row.max - row.min) / row.step)));
             i <= count; ++i)
        {
          const double value = row.min + i * row.step;
          const auto text = row.integer ? std::to_string(int(std::round(value))) : fmt::format("{:.6g}", value);
          row.choices.push_back({text, fmt::format("{:.{}f}{}", value, row.decimals, row.suffix), ""});
        }
      }
      std::erase_if(row.choices, [&](const Choice &choice) { return !caps.Allows(choice.only); });
      if (row.key == "native_temporal_upscaler" || row.key == "native_frame_generation")
      {
        const bool generation = row.key == "native_frame_generation";
        std::erase_if(row.choices, [&](const Choice &choice)
        {
          const auto provider = Unquote(choice.value);
          if (provider == "fsr3") return generation ? !caps.fg3 : !caps.fsr3;
          if (provider == "fsr4") return generation ? !caps.fg4 : !caps.fsr4;
          if (provider == "xess") return !caps.xess;
          if (provider == "dlss") return generation ? !caps.dlss_fg : !caps.dlss;
          return false;
        });
      }
      rows.push_back(std::move(row));
    }
    Bindings(rows);
    return rows;
  }
}
