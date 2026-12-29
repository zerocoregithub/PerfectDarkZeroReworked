#pragma once
#include "pdz_gameplay_hud.h"
#include <cmath>
#include <chrono>

namespace pdz::hud {
// XUI renders in 1280x720 logical coordinates. A group and its children
// use absolute matrices. Reuse one mapping so button glyphs stay aligned.
struct PromptLayout {
  float scale = 1.f, dx = 0.f, dy = 0.f;
  static PromptLayout For(Message kind, float x, float y, float w, float h) {
    if (!(w > 0 && w <= 1280 && h > 0 && h <= 720) ||
        !std::isfinite(x) || !std::isfinite(y)) return {};
    if (kind == Message::Pickup) {
      // Canvas-sized parents contain an already positioned icon strip.
      // Compress about the lower centre, keeping off-screen animation.
      if (w > 840 || h > 260) return {.64f, 640.f*.36f, 524.f-360.f*.64f};
      return {.64f, 640.f-.64f*(x+w*.5f), 524.f-.64f*(y+h*.5f)};
    }
    if (kind != Message::Prompt && kind != Message::Context) return {};
    const float row = kind == Message::Context ? 620.f : 578.f;
    return {.78f, 640.f-.78f*(x+w*.5f), row-.78f*(y+h*.5f)};
  }
};

// Only the native update icon is timed. Repeated presentation of the same
// message must not renew its lifetime.
struct UpdateTimer {
  using Clock = std::chrono::steady_clock;
  Clock::time_point start{}, last{};
  uint32_t owner=0, text[3]{};
  void Observe(unsigned slot, uint32_t hash, Clock::time_point now) {
    if(slot<3 && hash && text[slot]!=hash){text[slot]=hash; start=now;}
  }
  float Alpha(uint32_t handle, Clock::time_point now) {
    using namespace std::chrono;
    if(handle!=owner || now-last>milliseconds(750)) {
      owner=handle;
      start=now;
    }
    last=now;
    const auto age=duration<float>(now-start).count();
    return age<=4.f?1.f:age>=4.5f?0.f:(4.5f-age)*2.f;
  }
};
}
