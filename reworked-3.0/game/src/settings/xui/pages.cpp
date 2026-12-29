#include "pages.h"

#include <algorithm>
#include <charconv>

namespace pc_settings::xui
{
  std::string Route(const std::string &name) { return "pdz_pc_" + name + ".xur"; }

  void StepPage(Page &page, size_t count, bool next)
  {
    const size_t last = count ? (count - 1) / kPageSize * kPageSize : 0;
    page.offset = std::min(page.offset, last);
    if (next) page.offset = std::min(page.offset + kPageSize, last);
    else page.offset = page.offset >= kPageSize ? page.offset - kPageSize : 0;
  }

  std::string ValueLabel(const Entry &entry)
  {
    if (entry.row.kind == RowKind::kKeybind)
    {
      const auto keys = Unquote(entry.current);
      return keys.empty() ? "Unbound" : keys;
    }
    for (const auto &choice : entry.row.choices)
      if (rex::launcher::SameValue(choice.value, entry.current)) return choice.label;
    return Unquote(entry.current);
  }

  PageContent Describe(const Page &page, const Session &session, bool paused)
  {
    PageContent content;
    content.title = "PC SETTINGS";
    content.help = session.Message();
    auto add = [&](std::string label, std::string route, std::string help, bool enabled = true)
      { content.items.push_back({std::move(label), Route(route), std::move(help), enabled}); };
    if (page.kind == PageKind::kRoot)
    {
      for (const auto *name : kSections)
        add(name, std::string("page_") + name, std::string(name) + " settings.");
      add("Apply", "action_apply", "Changes save automatically. Apply now to confirm a reset or retry a save.");
      add("Discard", "action_discard", "Discard unsaved changes only.");
      add("Reset", "action_reset", "Restore PC settings and bindings from release defaults. Select Apply to save.");
      if (session.PendingRestart()) content.help += " Restart required for some settings.";
    }
    else if (page.kind == PageKind::kConfirm)
    {
      content.title = "UNSAVED CHANGES";
      content.help = "Apply your changes before leaving PC Settings?";
      add("Apply and return", "action_apply_exit", "Apply and save, then return to the game menu.");
      add("Discard and return", "action_discard_exit", "Keep your previous settings.");
      add("Cancel", "action_cancel_exit", "Continue editing PC Settings.");
    }
    else if (page.kind == PageKind::kSection)
    {
      content.title += " / " + page.section;
      if(page.section=="Profiles"){
        for(int i=1;i<=3;i++){
          auto n=std::to_string(i);
          add("Save "+n,"action_Save"+n,"Save gameplay, HUD and controls. Display and saves are excluded.");
          if(session.HasProfile(i))add("Load "+n,"action_Load"+n,"Apply this slot after confirmation.");
          else add("Empty slot "+n,"action_none","Save settings to this slot before loading.");
        }
        return content;
      }
      if(page.section=="Restart" || page.section.starts_with("Save") || page.section.starts_with("Load")){
        const bool restart=page.section=="Restart";
        content.title=restart?"RESTART GAME?":(page.section.starts_with("Save")?"SAVE TO SLOT ":"LOAD SLOT ")+page.section.substr(4)+"?";
        add("Cancel","action_abort","Keep current settings and return.");
        add("Confirm","action_confirm",restart?"Unsaved gameplay progress will be lost.":page.section.starts_with("Save")?"Replace this slot. The previous file is backed up.":"Replace current gameplay and control settings.");
        return content;
      }
      auto entries = session.Page(page.section);
      const size_t end = std::min(entries.size(), page.offset + kPageSize);
      for (size_t i = std::min(page.offset, end); i < end; ++i)
      {
        const auto index = entries[i];
        const auto &entry = session.At(index);
        std::string label = entry.row.label;
        if (entry.Changed()) label += " *";
        if (entry.Restart()) label += " [R]";
        const bool binding = entry.row.kind == RowKind::kKeybind;
        const bool slider = entry.row.kind == RowKind::kSlider;
        add(label, binding ? "bind_" + std::to_string(index) : slider
            ? "slider_" + std::to_string(index) : "action_none",
            session.Help(index), session.Enabled(index));
        content.items.back().value = ValueLabel(entry);
        if (!binding && !slider) content.items.back().selection = index;
      }
      if (page.section == "Reworked" && !page.offset)
      {
        add("My presets","page_Profiles","Save and load three personal profiles.");
        add("Gameplay","page_Gameplay","Movement, dodge, reload and interactions.");
        add("Aim and zoom","page_Aiming","Sway, aim assist and zoom controls.");
        add("Camera","page_Camera","Weapon positioning and third person.");
        add("Visuals","page_Visuals","Weapon models, threat vision and colour.");
        add("Restart game","action_Restart","Restart after saving settings. Unsaved progress will be lost.");
        add("HUD and scope", "page_HUD", "Classic HUD, health and ammo timers, zoom and original HUD visibility.");
        add("Cursor", "page_Cursor", "Hip-fire and ADS styles, size, colour and opacity.");
      }
      // Three shortcuts fit alongside six settings and Next on the first page.
      if (page.section == "Controller" && !page.offset)
      {
        add("Gameplay buttons", "page_Gamepad", "Map physical buttons for gameplay.");
        add("Menu buttons", "page_MenuPad", "Use separate assignments in game menus.");
        add("Extra buttons", "page_Extras", "Map rear buttons, touch sensors and trackpads.");
      }
      if (page.section == "Controls")
        add("Key bindings", "page_Bindings", "Keyboard, mouse and PC action bindings.");
      // Enabled in the main menu too: a disabled row can't be focused to show its help.
      if (page.section == "Graphics")
        add("Compare graphics", paused ? "action_compare" : "action_none", paused
            ? "Drag the divider to compare a live setting with a proposed value. Accepted changes save automatically."
            : "Available while paused during a mission.");
      if (page.offset) add("Previous page", "action_previous", "Previous settings.");
      if (end < entries.size()) add("Next page", "action_next", "More settings.");
    }
    else if (page.kind == PageKind::kSlider)
    {
      const auto &entry = session.At(page.entry);
      content.title = "PC SETTINGS | " + entry.row.label;
      content.help.clear();
      add(entry.row.label, "action_none", session.Help(page.entry), session.Enabled(page.entry));
    }
    else if (page.kind == PageKind::kBinding)
    {
      const auto &entry = session.At(page.entry);
      const bool single = SingleKeyBinding(entry.row);
      const bool enabled = session.Enabled(page.entry);
      content.title = entry.row.label;
      content.help = "Current: " + ValueLabel(entry) + (entry.Changed()
          ? ". Pending save."
          : ". Esc cancels capture; Delete clears.");
      add("Replace binding", "action_replace", single
          ? "Press a single key, without Shift, Ctrl or Alt."
          : "Press a key, mouse button or wheel direction.", enabled);
      if (!single)
      {
        add("Add binding", "action_add", "Add an alternative key or combination.", enabled);
        add("Remove last binding", "action_remove", "Remove the last assigned key.", enabled);
      }
      add("Clear binding", "action_clear", "Leave this action unbound.", enabled);
    }
    return content;
  }

  bool ParsePage(const std::string &route, Page &page)
  {
    if (route == "root") { page = {}; return true; }
    if (route.starts_with("page_"))
    {
      page = {PageKind::kSection, route.substr(5)};
      return page.section == "Display" || page.section == "Graphics" || page.section == "Controls" ||
             page.section == "Game" || page.section == "Reworked" || page.section == "Controller" || page.section == "Gyro" ||
             page.section == "HUD" || page.section == "Cursor" || page.section == "Gamepad" || page.section == "MenuPad" || page.section == "Extras" ||
             page.section == "Bindings" ||
             page.section=="Profiles" || page.section=="Gameplay" || page.section=="Aiming" || page.section=="Camera" || page.section=="Visuals";
    }
    const bool binding = route.starts_with("bind_");
    if (!binding && !route.starts_with("slider_")) return false;
    const auto number = route.substr(binding ? 5 : 7);
    size_t index = 0;
    auto parsed = std::from_chars(number.data(), number.data() + number.size(), index);
    if (parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size()) return false;
    page = {binding ? PageKind::kBinding : PageKind::kSlider, {}, index};
    return true;
  }
}
