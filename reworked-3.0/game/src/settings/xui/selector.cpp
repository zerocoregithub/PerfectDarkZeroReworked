#include <rex/cvar.h>
#include "selector.h"

#include <rex/ppc/stack.h>
#include "controller.h"
#include "../../guest_memory.h"

REX_EXTERN(sub_823F4940); // native value control key handler, including edit mode/sounds

namespace pc_settings::xui
{
  std::optional<SelectorRef> FindSelector(Controller &controller, uint32_t handle)
  {
    if (!handle || controller.closed) return {};
    for (auto &[scene, view] : controller.views)
      for (size_t slot = 0; slot < view.selectors.size(); ++slot)
        if (view.selectors[slot].handle == handle) return SelectorRef{view, slot};
    return {};
  }

  bool BuildSelector(Api &api, View &view, size_t slot)
  {
    const auto button = api.Create("DarkXuiValueButton");
    if (!button) return false;
    api.Style(view.navigation_buttons[slot], button);
    api.String(button, "Visual", "DarkXuiValueButton");
    api.String(button, "Id", "pdz_pc_selector_" + std::to_string(slot));
    api.String(button, "InfoScene", InfoRoute(view.scene, slot));
    std::array<float, 3> position{};
    if (!api.ReadPosition(view.navigation_buttons[slot], position) || !api.Position(button, position))
    { api.Destroy(button); return false; }
    api.Boolean(button, "Show", false);
    api.Boolean(button, "Enabled", false);
    if(auto flag=rex::cvar::GetFlagInfo("pdz_large_menu");flag && flag->getter()=="true")api.Enlarge(button);
    view.selectors.push_back({api.Handle(button), 0});
    if (api.Add(view.scene, button)) return true;
    api.Destroy(button);
    view.selectors.pop_back();
    return false;
  }

  void SelectRowControl(Api &api, View &view, size_t slot, bool selector)
  {
    const auto navigation = view.navigation_buttons[slot];
    const auto value = slot < view.selectors.size() ? view.selectors[slot].handle : 0;
    const auto wanted = selector && value ? value : navigation;
    if (view.buttons[slot] == wanted) return;
    const auto hidden = view.buttons[slot];
    api.Boolean(hidden, "Enabled", false);
    api.Boolean(hidden, "Show", false);
    api.String(hidden, "Id", "pdz_pc_hidden_" + std::to_string(slot));
    api.String(wanted, "Id", "pdz_pc_row_" + std::to_string(slot));
    view.buttons[slot] = wanted;
  }

  bool StepSelector(Controller &controller, const SelectorRef &row, bool next)
  {
    auto &view = row.view;
    if (controller.current_scene != view.scene || row.slot >= view.items.size()) return false;
    const auto &item = view.items[row.slot];
    if (!item.enabled || !item.selection ||
        view.buttons[row.slot] != view.selectors[row.slot].handle) return false;
    const size_t entry = *item.selection;
    if (!controller.session.Enabled(entry)) return false;
    const auto &choices = controller.session.At(entry).row.choices;
    if (choices.size() < 2) return false;
    const size_t previous = controller.session.ValueIndex(entry);
    controller.session.Select(entry, (previous + (next ? 1 : choices.size() - 1)) % choices.size());
    view.last_selection = entry;
    controller.session.Message("Selection changed.");
    return true;
  }

  void SelectorKey(Api &api, uint32_t instance, uint16_t key)
  {
    const uint8_t zero[24]{};
    const auto payload = rex::ppc::stack_push(api.frame.ctx, api.base, zero, sizeof(zero));
    guest::Store32(api.base, payload, key);
    api.frame.ctx.r3.u64 = instance;
    api.frame.ctx.r4.u64 = payload;
    api.frame.ctx.r5.u64 = payload + 16;
    api.Call(sub_823F4940);
  }
}
