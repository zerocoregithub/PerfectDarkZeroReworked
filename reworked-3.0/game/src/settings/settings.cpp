#include "settings.h"

#include <rex/logging.h>
#include <rex/ui/window.h>
#include "input/capture.h"
#include "graphics_compare.h"
#include "input/slider_pointer.h"
#include "xui/controller.h"

namespace pc_settings
{
  void Initialize(rex::ui::Window *window)
  {
    auto &controller = xui::Get();
    std::lock_guard lock(controller.mutex);
    controller.closed = false;
    controller.caps = ProbeCapabilities();
    controller.request_exit = window ? std::function<void()>([window]
    {
      // Guest XUI callbacks must return before the host close path stops the
      // title. Use the same UI-thread close request as the window's X button.
      window->app_context().CallInUIThreadDeferred([window] { window->RequestClose(); });
    }) : std::function<void()>{};
    AttachCapture(window);
    AttachSliderPointer(window);
    REXLOG_INFO("PC Settings: XUI bridge initialized (Native={})", controller.caps.native);
  }

  void Shutdown()
  {
    DetachCapture();
    DetachSliderPointer();
    auto &controller = xui::Get();
    std::lock_guard lock(controller.mutex);
    controller.closed = true;
    comparison::Shutdown();
    // Title termination owns the remaining guest allocations. The UI may
    // still hold value pointers until its threads have stopped.
    for (auto &[scene, view] : controller.views)
      if (view.values) view.values->Abandon();
    controller.views.clear();
    controller.info_views.clear();
    controller.entry_points.clear();
    controller.current_scene = 0;
    controller.request_exit = {};
  }

  void OnRender(PPCContext &ctx, uint8_t *base, uint32_t object)
  {
    auto &controller = xui::Get();
    std::lock_guard lock(controller.mutex);
    if (controller.closed || controller.building ||
        (controller.views.empty() && controller.entry_points.empty() &&
         controller.info_views.empty())) return;
    xui::Api api(ctx, base);
    const auto handle = api.Handle(object);
    if (auto info = controller.info_views.find(handle); info != controller.info_views.end())
      controller.RefreshInfo(api, info->second);
    auto found = controller.views.find(handle);
    if (found != controller.views.end() && handle == controller.current_scene)
    {
      auto &view = found->second;
      comparison::Consume(controller.session, handle);
      // The stock scene's entrance timeline may show its original controls.
      for (auto element : view.stock) api.Boolean(element, "Show", false);
      controller.UpdateSliderPointer(api, view);
      controller.ReadSlider(api, view);
      if (!view.focused && !view.buttons.empty())
        for (size_t i = 0; i < view.items.size() && i < view.buttons.size(); ++i)
          if (view.items[i].enabled && (view.focused = api.Focus(view.buttons[i], view.user))) break;
      controller.Captured();
      if (!comparison::Active()) controller.session.FlushAutoApply();
      controller.Refresh(api, view);
    }
    for (const auto &entry : controller.entry_points)
    {
      if (entry.scene != handle) continue;
      // Entrance timelines can restore the stock button positions as well.
      for (const auto &[button, wanted] : entry.positions)
      {
        std::array<float, 3> position{};
        if (api.ReadPosition(button, position) && position != wanted) api.Position(button, wanted);
      }
      if (api.String(entry.above, "NavDown") != entry.id)
        api.String(entry.above, "NavDown", entry.id);
      if (api.String(entry.below, "NavUp") != entry.id)
        api.String(entry.below, "NavUp", entry.id);
    }
  }
}
