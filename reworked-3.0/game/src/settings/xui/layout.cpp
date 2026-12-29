#include <rex/cvar.h>
#include "controller.h"
#include "root_layout.h"
#include "selector.h"

namespace pc_settings::xui
{
  bool Controller::Build(Api &api, uint32_t scene, const Page &page)
  {
    View view;
    view.scene = scene;
    view.page = page;
    view.source = source;
    view.user = source.pause ? 0 : 255;
    view.parent = scene;
    for (auto element : api.Tree(scene))
    {
      const auto id = api.String(element, "Id");
      if (id == "header1" || id == "header2") view.header = element;
      if (!api.String(element, "GameValue").empty() || id.starts_with("option"))
      {
        if (!view.anchor) view.anchor = element;
        view.stock.push_back(element);
        api.Boolean(element, "Show", false);
        api.Boolean(element, "Enabled", false);
      }
    }
    if (!view.header || !view.anchor) return false;
    if (page.kind == PageKind::kSlider)
    {
      if (!BuildSlider(api, view)) return false;
      current_scene = scene;
      views.insert_or_assign(scene, std::move(view));
      Refresh(api, views.at(scene));
      return true;
    }
    // Game Setup supplies its actual header, footer, dimensions and transforms.
    // Its value-row visual keeps labels on the left and the selection bar wide.
    view.values = std::make_unique<RowValues>();
    if (!view.values->Valid()) return false;
    std::array<float, 3> origin{};
    if (!api.ReadPosition(view.anchor, origin)) return false;
    const auto visual = api.String(view.anchor, "Visual");
    // Register the page before initializing native value controls: their
    // initialization messages must already resolve to our draft, not GameValue.
    views.insert_or_assign(scene, std::move(view));
    auto &built = views.at(scene);
    auto scale_flag=rex::cvar::GetFlagInfo("pdz_large_menu");
    const bool large=scale_flag && scale_flag->getter()=="true";
    for (size_t i = 0; i < kMaxRows; ++i)
    {
      const uint32_t button = api.Create("DarkXuiInfoNavButton");
      if (!button) return false;
      api.Style(built.anchor, button);
      api.String(button, "Visual", visual.empty() ? "DarkXuiValueButton" : visual);
      api.String(button, "Id", "pdz_pc_row_" + std::to_string(i));
      api.String(button, "InfoScene", InfoRoute(scene, i));
      api.Position(button, std::array<float, 3>{origin[0], large ? 167.f + float(i) * 39.f : 180.f + float(i) * 36.f, origin[2]});
      if (page.kind == PageKind::kRoot && i < kSections.size() + kRootActions)
        LayoutRootButton(api, built, button, i);
      if(large)api.Enlarge(button);
      built.buttons.push_back(button);
      built.navigation_buttons.push_back(button);
      built.value_controls.push_back(api.Handle(button));
      if (!api.Add(scene, button)) { api.Destroy(button); return false; }
      // Paging can replace a selector with a slider or a navigation link.
      // Each slot keeps both native classes; Refresh exposes just one.
      if (page.kind == PageKind::kSection && page.section != "Bindings" && i < kPageSize &&
          !BuildSelector(api, built, i)) return false;
    }
    current_scene = scene;
    Refresh(api, built);
    return true;
  }
}
