#include "root_layout.h"

#include "controller.h"

namespace pc_settings::xui
{
  void LayoutRootButton(Api &api, const View &view, uint32_t button, size_t slot)
  {
    // The skin's static framed button keeps its label centered on focus.
    // Its figure is authored at 263x37: match the control to that geometry,
    // so text layout, the visible frame and the pointer hit area agree.
    constexpr float button_width = 263.f, button_height = 37.f, gap = 24.f;
    api.String(button, "Visual", "DarkButton_static");
    api.Number(button, "Width", button_width);
    api.Number(button, "Height", button_height);
    if (slot < kSections.size())
    {
      std::array<float, 3> origin{};
      api.ReadPosition(view.anchor, origin);
      api.Position(button, std::array<float, 3>{origin[0], 190.f + float(slot) * 43.f, origin[2]});
      return;
    }
    float width = 960.f;
    api.ReadNumber(view.scene, "Width", width);
    constexpr float total = kRootActions * button_width + (kRootActions - 1) * gap;
    const float x = (width - total) * .5f + float(slot - kSections.size()) * (button_width + gap);
    api.Position(button, std::array<float, 3>{x, 500.f, 0.f});
  }

  void LinkRootActions(Api &api, const View &view)
  {
    const size_t first = kSections.size();
    for (size_t i = 0; i < kRootActions; ++i)
    {
      const auto button = view.buttons[first + i];
      const auto id = [](size_t slot) { return "pdz_pc_row_" + std::to_string(slot); };
      api.String(button, "NavLeft", id(first + (i + kRootActions - 1) % kRootActions));
      api.String(button, "NavRight", id(first + (i + 1) % kRootActions));
      api.String(button, "NavUp", id(first - 1));
      api.String(button, "NavDown", id(0));
    }
  }
}
