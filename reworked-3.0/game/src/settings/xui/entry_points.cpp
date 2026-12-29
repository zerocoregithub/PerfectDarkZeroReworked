#include "controller.h"

#include <algorithm>
#include <cctype>
#include <rex/logging.h>
#include "../../guest_memory.h"
#include "../../utils.h"

namespace pc_settings::xui
{
  namespace
  {
    std::string Lower(std::string text)
    {
      for (char &c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
      return text;
    }
  }

  std::vector<uint32_t> Navigation(Api &api, uint32_t scene)
  {
    std::vector<uint32_t> rows;
    for (auto handle : api.Tree(scene))
    {
      const auto id = Lower(api.String(handle, "Id"));
      if (id == "a_button" || id == "b_button" || id.starts_with("pdz_pc_")) continue;
      if (!api.String(handle, "PressPath").empty()) rows.push_back(handle);
    }
    std::ranges::sort(rows, [&](uint32_t a, uint32_t b)
    {
      std::array<float, 3> left{}, right{};
      api.ReadPosition(a, left);
      api.ReadPosition(b, right);
      return left[1] < right[1];
    });
    return rows;
  }

  bool Controller::CheckAvailability()
  {
    available = session.Begin(utils::SettingsDir(), SchemaDirectory(), caps);
    return available;
  }

  void Controller::Observe(Api &api, const Source &created, uint32_t scene)
  {
    if (!scene) return;
    std::erase_if(entry_points, [&](const EntryPoint &entry) { return !api.Object(entry.scene); });
    std::erase_if(views, [&](const auto &entry) { return !api.Object(entry.first); });
    std::erase_if(info_views, [&](const auto &entry) { return !api.Object(entry.first); });
    if (ObserveMainMenu(api, created, scene)) return;
    const auto path = Lower(created.path + " " + api.String(scene, "Id"));
    const bool pause = path.find("ingame") != std::string::npos &&
                       path.find("start") != std::string::npos;
    const bool possible_options = path.find("option") != std::string::npos ||
                                  path.find("setting") != std::string::npos;
    if (!pause && !possible_options) return;
    auto rows = Navigation(api, scene);
    uint32_t pause_parent = 0, arena_above = 0, arena_exit = 0;
    float arena_pitch = 0.f;
    size_t insert = rows.size();
    if (pause)
    {
      const auto entries = FindPauseEntries(api, scene);
      if (!entries) return;
      rows = entries->rows;
      pause_parent = entries->parent;
      insert = entries->insert;
      arena_above = entries->above;
      arena_exit = entries->exit;
      arena_pitch = entries->pitch;
    }
    bool audio = false, video = false;
    for (auto handle : rows)
    {
      const auto identity = Lower(api.String(handle, "Id") + " " + api.String(handle, "PressPath"));
      audio |= identity.find("audio") != std::string::npos;
      video |= identity.find("video") != std::string::npos;
    }
    if ((!pause && (!(audio && video) || rows.size() > 12)) || rows.empty()) return;
    for (auto handle : api.Tree(scene))
      if (api.String(handle, "Id") == "pdz_pc_entry") return;
    source = created;
    source.pause = pause;
    for (auto row : rows)
    {
      const auto path = api.String(row, "PressPath");
      if (path.find("gamesetup") != std::string::npos) source.template_path = path;
    }
    CheckAvailability();
    const uint32_t anchor = pause ? rows.front() : rows.back();
    const uint32_t parent = pause ? pause_parent : api.Parent(anchor);
    if (!parent) return;
    const uint32_t button = api.Create(pause ? "XuiNavButton" : "DarkXuiInfoNavButton");
    if (!button) return;
    api.Style(anchor, button);
    api.String(button, "Id", "pdz_pc_entry");
    api.String(button, "Text", available ? "PC SETTINGS" : "PC SETTINGS [unavailable]");
    api.String(button, "PressPath", Route("root"));
    if (!pause) api.String(button, "InfoScene", InfoRoute(0, 0));
    api.Boolean(button, "Enabled", available);
    if (!api.Add(parent, button)) { api.Destroy(button); return; }
    std::array<float, 3> at{};
    api.ReadPosition(anchor, at);
    EntryPoint entry{pause ? parent : scene, button, pause ? 0u : 255u, {}};
    uint32_t above = 0, below = 0;
    if (arena_exit)
    {
      // The game hides rows by walking NavDown and moving every later row up.
      // Join that chain just before Exit and leave the positions to the game:
      // a wrong link makes the walk loop, and fixed positions undo its moves.
      above = arena_above;
      below = arena_exit;
      std::array<float, 3> exit{};
      api.ReadPosition(arena_exit, exit);
      at[1] = exit[1];
      api.Position(button, at);
      exit[1] += arena_pitch;
      api.Position(arena_exit, exit);
    }
    else
    {
      float top = 190.f, spacing = std::min(62.f, 315.f / float(rows.size()));
      if (pause)
      {
        std::array<float, 3> first{}, second{};
        api.ReadPosition(rows.front(), first);
        api.ReadPosition(rows[1], second);
        top = first[1];
        spacing = std::min(second[1] - first[1], (575.f - top) / float(rows.size()));
      }
      for (size_t i = 0; i < rows.size(); ++i)
      {
        std::array<float, 3> position{};
        api.ReadPosition(rows[i], position);
        position[1] = top + float(i + (i >= insert ? 1 : 0)) * spacing;
        api.Position(rows[i], position);
        entry.positions.emplace_back(rows[i], position);
      }
      at[1] = top + float(insert) * spacing;
      api.Position(button, at);
      entry.positions.emplace_back(button, at);
      above = rows[(insert + rows.size() - 1) % rows.size()];
      below = rows[insert % rows.size()];
    }
    entry.above = above;
    entry.below = below;
    api.String(button, "NavUp", api.String(above, "Id"));
    api.String(button, "NavDown", api.String(below, "Id"));
    api.String(above, "NavDown", "pdz_pc_entry");
    api.String(below, "NavUp", "pdz_pc_entry");
    entry_points.push_back(std::move(entry));
    REXLOG_INFO("PC Settings: added native XUI entry to {} ({} stock rows, available={})",
                created.path, rows.size(), available);
  }

}
