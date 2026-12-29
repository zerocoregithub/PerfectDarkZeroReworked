#include "controller.h"

#include <algorithm>
#include <rex/logging.h>
#include "root_layout.h"
#include "selector.h"
#include "../input/capture.h"
#include "../graphics_compare.h"

REX_EXTERN(__imp__sub_827814D8); // navigate back to the existing scene

bool QueueReworkedRestart();
namespace pc_settings::xui
{
  Controller &Get()
  {
    static Controller controller;
    return controller;
  }

  void Controller::Refresh(Api &api, View &view)
  {
    const auto content = Describe(view.page, session, view.source.pause);
    if (view.drawn_title != content.title)
    {
      api.String(view.header, "Text", Upper(content.title));
      view.drawn_title = content.title;
    }
    const bool changed = view.items != content.items;
    if (!changed) return;
    const auto previous_focus = api.Focus(view.user);
    const auto old_focus = std::ranges::find(view.buttons, previous_focus);
    const size_t focused_slot = size_t(old_focus - view.buttons.begin());
    const auto previous_items = std::move(view.items);
    view.items = content.items;
    for (size_t i = 0; i < view.buttons.size(); ++i)
    {
      if (i >= content.items.size())
      {
        if (!view.slider) SelectRowControl(api, view, i, false);
        api.Boolean(view.buttons[i], "Show", false);
        api.Boolean(view.buttons[i], "Enabled", false);
        continue;
      }
      const auto &item = content.items[i];
      const auto previous_button = view.buttons[i];
      if (!view.slider) SelectRowControl(api, view, i, item.selection.has_value());
      const auto button = view.buttons[i];
      const auto *previous = i < previous_items.size() && button == previous_button
          ? &previous_items[i] : nullptr;
      if (view.values) view.values->Set(api.base, i, Upper(item.value));
      api.Boolean(button, "Show", true);
      if (!previous || previous->enabled != item.enabled)
        api.Boolean(button, "Enabled", item.enabled);
      if (!view.slider && (!previous || previous->label != item.label || previous->enabled != item.enabled))
        api.String(button, "Text", Upper(item.enabled ? item.label : item.label + " [unavailable]"));
      std::string route = item.route;
      const auto marker = route.find("pdz_pc_action_");
      if (marker != std::string::npos)
      {
        auto action = route.substr(marker + 14);
        if (auto end = action.find(".xur"); end != std::string::npos) action.resize(end);
        route = ActionRoute(view.scene, action);
      }
      if (!item.selection)
        api.String(button, "PressPath", item.enabled ? route : ActionRoute(view.scene, "none"));
      const size_t count = std::min(content.items.size(), view.buttons.size());
      api.String(button, "NavUp", "pdz_pc_row_" + std::to_string((i + count - 1) % count));
      api.String(button, "NavDown", "pdz_pc_row_" + std::to_string((i + 1) % count));
    }
    if (view.page.kind == PageKind::kRoot) LinkRootActions(api, view);
    if (focused_slot < view.buttons.size())
    {
      const bool valid = focused_slot < content.items.size() && content.items[focused_slot].enabled;
      if (valid)
      {
        if (previous_focus != view.buttons[focused_slot]) api.Focus(view.buttons[focused_slot], view.user);
      }
      else
        for (size_t i = 0; i < content.items.size(); ++i)
          if (content.items[i].enabled) { api.Focus(view.buttons[i], view.user); break; }
    }
  }

  void Controller::Captured()
  {
    auto captured = TakeCapture();
    if (!captured || captured->index >= session.Entries().size()) return;
    if (!captured->key) { session.Message("Binding capture cancelled."); return; }
    const auto &entry = session.At(captured->index);
    auto text = *captured->key;
    bool duplicate = false;
    if (!text.empty())
      for (const auto &other : session.Entries())
      {
        if (&other == &entry || other.row.kind != RowKind::kKeybind) continue;
        const auto tokens = "," + Unquote(other.current) + ",";
        duplicate |= tokens.find("," + text + ",") != std::string::npos;
      }
    if (captured->append && !text.empty())
    {
      const auto previous = Unquote(entry.current);
      if (("," + previous + ",").find("," + text + ",") != std::string::npos)
      { session.Message("This key is already assigned to this action."); return; }
      if (!previous.empty()) text = previous + "," + text;
      if (std::ranges::count(text, ',') >= 4)
      { session.Message("An action supports up to four bindings, as in Launcher."); return; }
    }
    session.SetBinding(captured->index, text);
    session.Message(duplicate ? "Binding changed. Warning: this key is also used by another action."
                              : "Binding changed.");
  }

  void Controller::Action(Api &api, uint32_t scene, const std::string &action)
  {
    if (action == "exit_game")
    {
      if (session.FlushAutoApply(true)) ExitGame(api, scene);
      return;
    }
    const auto found = views.find(scene);
    if (found == views.end())
    {
      REXLOG_WARN("PC Settings: ignored action {} for expired scene {:08X}", action, scene);
      return;
    }
    auto &view = found->second;
    if(scene==current_scene && view.page.kind==PageKind::kSection &&
       ((view.page.section=="Reworked" && action=="Restart") ||
        (view.page.section=="Profiles" && action.size()==5 && action.back()>='1' && action.back()<='3' &&
         (action.starts_with("Save") || action.starts_with("Load"))))){
      view.page.section=action;
      Refresh(api,view);
      return;
    }
    if (action=="abort" || action=="confirm") {
      if(scene!=current_scene || view.page.kind!=PageKind::kSection)return;
      const auto section=view.page.section;
      if(section!="Restart" && !section.starts_with("Save") && !section.starts_with("Load"))return;
      if(action=="confirm"){
        if(section=="Restart"){
          if(!session.FlushAutoApply(true) || session.Dirty())session.Message("Apply or discard changes first.");
          else if(request_exit && QueueReworkedRestart()){request_exit();return;}
          else session.Message("Could not start the replacement process.");
          Refresh(api,view);return;
        }
        session.Profile(section.back()-'0',section.starts_with("Save"));
      }
      view.page.section=section=="Restart"?"Reworked":"Profiles";
      Refresh(api,view);
      return;
    }
    if (action == "compare")
    {
      if (scene == current_scene && view.source.pause &&
          view.page.kind == PageKind::kSection && view.page.section == "Graphics")
        comparison::Open(session, scene, view.last_selection);
      return;
    }
    current_scene = scene;
    if (action == "apply" || action == "apply_exit")
    {
      if (!session.Apply()) { Refresh(api, view); return; }
    }
    if (action == "discard" || action == "discard_exit") session.Discard();
    if (action == "reset") session.Reset();
    if (action.ends_with("_exit") && action != "cancel_exit")
    {
      api.frame.ctx.r3.u64 = view.back[0];
      api.frame.ctx.r4.u64 = view.back[1];
      api.frame.ctx.r5.u64 = view.back[2];
      api.Call(__imp__sub_827814D8);
      if (int32_t(api.frame.ctx.r3.u32) >= 0) current_scene = view.back[1];
      else { session.Message("Couldn't return to the previous menu."); Refresh(api, view); }
      return;
    }
    if (action == "cancel_exit") view.page = {};
    if (action == "next" || action == "previous")
    {
      size_t count = 0;
      if (view.page.kind == PageKind::kSection) count = session.Page(view.page.section).size();
      StepPage(view.page, count, action == "next");
    }
    if (action == "replace" || action == "add")
    {
      const bool single = SingleKeyBinding(session.At(view.page.entry).row);
      if (action == "add" && single) session.Message("This shortcut takes a single key.");
      else if (!StartCapture(view.page.entry, action == "add", single))
        session.Message("Key capture is unavailable.");
    }
    if (action == "clear") session.SetBinding(view.page.entry, "");
    if (action == "remove")
    {
      auto keys = Unquote(session.At(view.page.entry).current);
      const auto comma = keys.rfind(',');
      session.SetBinding(view.page.entry, comma == std::string::npos ? "" : keys.substr(0, comma));
    }
    Refresh(api, view);
  }
}
