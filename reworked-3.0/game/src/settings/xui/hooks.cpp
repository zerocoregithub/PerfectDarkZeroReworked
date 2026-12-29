#include "controller.h"

#include <rex/logging.h>
#include "../../guest_memory.h"
#include "../input/capture.h"
#include "../input/slider_pointer.h"

REX_EXTERN(__imp__sub_8277F7F0); // XuiSceneCreate(base, path, init_data, out)
REX_EXTERN(__imp__sub_827814D8); // XuiSceneNavigateBack(scene, destination, user)

namespace
{
  // Keep the guard active over both the original loader and our property
  // operations: resource visuals may create their own nested scenes.
  struct Building
  {
    bool &flag;
    bool previous;
    explicit Building(bool &value) : flag(value), previous(value) { flag = true; }
    ~Building() { flag = previous; }
  };
}

REX_HOOK_RAW(sub_8277F7F0)
{
  auto &controller = pc_settings::xui::Get();
  std::lock_guard lock(controller.mutex);
  const pc_settings::xui::Source source{pc_settings::xui::ReadText(base, ctx.r3.u32),
                                      pc_settings::xui::ReadText(base, ctx.r4.u32)};
  const uint32_t output = ctx.r6.u32;
  const auto marker = source.path.find("pdz_pc_");
  if (marker == std::string::npos)
  {
    if (controller.building || controller.closed) { __imp__sub_8277F7F0(ctx, base); return; }
    __imp__sub_8277F7F0(ctx, base);
    if (int32_t(ctx.r3.u32) >= 0 && guest::Readable(output, 4))
    {
      pc_settings::xui::Api api(ctx, base);
      Building guard(controller.building);
      controller.Observe(api, source, guest::Load32(base, output));
    }
    return;
  }
  if (controller.closed)
  {
    if (guest::Readable(output, 4, true)) guest::Store32(base, output, 0);
    ctx.r3.u64 = 0x80004005u;
    return;
  }
  pc_settings::xui::Api api(ctx, base);
  auto route = source.path.substr(marker + 7);
  if (auto end = route.find(".xur"); end != std::string::npos) route.resize(end);
  uint32_t owner = 0;
  size_t slot = 0;
  if (pc_settings::xui::ParseInfo(route, owner, slot))
  {
    Building guard(controller.building);
    api.frame.ctx.r3.u64 = source.base.empty() ? 0 : api.Wide(source.base);
    api.frame.ctx.r4.u64 = api.Wide(!owner && slot == pc_settings::xui::kExitGameInfo
        ? "aid_darkxui_frontend_info_options_xur" : "aid_darkxui_frontend_info_camera_bob_xur");
    api.frame.ctx.r5 = ctx.r5;
    api.frame.ctx.r6.u64 = output;
    api.Call(__imp__sub_8277F7F0);
    ctx.r3 = api.frame.ctx.r3;
    if (int32_t(ctx.r3.u32) >= 0 && guest::Readable(output, 4))
    {
      const auto scene = guest::Load32(base, output);
      if (!controller.BuildInfo(api, scene, owner, slot))
        REXLOG_ERROR("PC Settings: native info card is missing its title or description");
    }
    return;
  }
  std::string action;
  if (pc_settings::xui::ParseAction(route, owner, action))
  {
    Building guard(controller.building);
    controller.Action(api, owner, action);
    if (guest::Readable(output, 4, true)) guest::Store32(base, output, 0);
    ctx.r3.u64 = 0x80004004u; // no new scene: the existing PC page was updated
    return;
  }
  pc_settings::xui::Page page;
  if (!pc_settings::xui::ParsePage(route, page) ||
      (route == "root" && !controller.CheckAvailability()) ||
      ((page.kind == pc_settings::xui::PageKind::kSlider ||
        page.kind == pc_settings::xui::PageKind::kBinding) && page.entry >= controller.session.Entries().size()) ||
      controller.source.path.empty())
  {
    if (guest::Readable(output, 4, true)) guest::Store32(base, output, 0);
    ctx.r3.u64 = 0x80004005u;
    REXLOG_WARN("PC Settings: cannot open {}: {}", route, controller.session.Message());
    return;
  }
  Building guard(controller.building);
  if ((page.kind == pc_settings::xui::PageKind::kSlider &&
       controller.session.At(page.entry).row.kind != pc_settings::RowKind::kSlider) ||
      (page.kind == pc_settings::xui::PageKind::kBinding &&
       controller.session.At(page.entry).row.kind != pc_settings::RowKind::kKeybind))
  {
    if (guest::Readable(output, 4, true)) guest::Store32(base, output, 0);
    ctx.r3.u64 = 0x80004005u;
    return;
  }
  // Load a fresh copy of the stock source scene: all art, animations, fonts,
  // sounds and the scene history remain owned by the game's XUI runtime.
  api.frame.ctx.r3.u64 = controller.source.base.empty() ? 0 : api.Wide(controller.source.base);
  api.frame.ctx.r4.u64 = api.Wide(!controller.source.template_path.empty() ? controller.source.template_path : controller.source.pause
      ? "aid_darkxui_ingame_large_options_gamesetup_xur"
      : "aid_darkxui_frontend_menu_options_gamesetup_xur");
  api.frame.ctx.r5 = ctx.r5;
  api.frame.ctx.r6.u64 = output;
  api.Call(__imp__sub_8277F7F0);
  ctx.r3 = api.frame.ctx.r3;
  if (int32_t(ctx.r3.u32) < 0 || !guest::Readable(output, 4)) return;
  const uint32_t scene = guest::Load32(base, output);
  if (!controller.Build(api, scene, page))
  {
    REXLOG_ERROR("PC Settings: couldn't construct page {} in scene {:08X}", route, scene);
    api.Destroy(scene);
    controller.views.erase(scene);
    guest::Store32(base, output, 0);
    ctx.r3.u64 = 0x80004005u;
  }
}

REX_HOOK_RAW(sub_827814D8)
{
  auto &controller = pc_settings::xui::Get();
  std::lock_guard lock(controller.mutex);
  if (controller.views.empty()) { __imp__sub_827814D8(ctx, base); return; }
  uint32_t scene = ctx.r3.u32, destination = ctx.r4.u32;
  {
    pc_settings::xui::Api api(ctx, base);
    scene = api.Handle(scene);
    destination = api.Handle(destination);
  }
  const auto found = controller.views.find(scene);
  if (found != controller.views.end())
  {
    pc_settings::CancelCapture();
    pc_settings::ClearSliderPointer();
    controller.session.FlushAutoApply(true);
    auto &view = found->second;
    if ((view.page.kind == pc_settings::xui::PageKind::kRoot ||
         view.page.kind == pc_settings::xui::PageKind::kConfirm) && controller.session.Dirty())
    {
      view.back = {ctx.r3.u32, ctx.r4.u32, ctx.r5.u32};
      view.page.kind = pc_settings::xui::PageKind::kConfirm;
      pc_settings::xui::Api api(ctx, base);
      controller.Refresh(api, view);
      ctx.r3.u64 = 0;
      return;
    }
  }
  const bool leaving_pc = found != controller.views.end();
  __imp__sub_827814D8(ctx, base);
  if (leaving_pc && int32_t(ctx.r3.u32) >= 0)
  {
    controller.current_scene = destination;
    if (controller.views.contains(destination)) controller.source = controller.views.at(destination).source;
  }
}
