#pragma once

#include <atomic>
#include <cstdint>

struct PPCContext;

namespace pdz::hud {
inline constexpr uint32_t Impact = 1u << 12;
inline constexpr uint32_t Status = 1, Reticle = 2, Scope = 4, AdsReticle = 8, AdsDot = 16;
extern std::atomic<uint32_t> features;
void Initialize();
bool Draw(const PPCContext& ctx, uint8_t* base, uint32_t object, uint32_t view,
          uint32_t flags, bool point_valid, float point_x, float point_y);
void ClearReplacement();
bool ConsumeReplacement(uint32_t object);
}

namespace pdz::hud {
inline constexpr uint32_t HideMeters=32, HideAll=64, HideObjectives=128, HidePrompts=256, HideCursor=512;
inline constexpr uint32_t FadeUpdates=1u << 13;
inline constexpr uint32_t NativeMask=FadeUpdates|HideMeters|HideAll|HideObjectives|HidePrompts|Scope;
enum class Message : uint8_t { None, Objective, Detail, Prompt, Context, Pickup, UpdateIcon, UpdateText };
bool SkipElement(uint8_t* base,uint32_t handle,uint32_t element,uint32_t flags,
                 Message* message=nullptr);

// Only the two foreground text calls in the TU0 presenter. The intervening
// image call (0x8278E6FC) must retain the original controller glyph colours.
constexpr uint32_t MessageTint(Message kind,uint32_t caller,uint32_t argb) {
  if(kind==Message::None || (caller!=0x8278E5B8 && caller!=0x8278E7F0))return argb;
  const auto r=(argb>>16)&255, g=(argb>>8)&255, b=argb&255;
  // Preserve black outlines, red failures and amber warnings.
  if((r<48 && g<48 && b<48) || (r>g+32 && r>b+32) ||
     (r>170 && g>125 && b+65<g && r>=g))return argb;
  const auto rgb=kind==Message::Detail?0x80e8d0u:
                 (kind==Message::Prompt || kind==Message::Context || kind==Message::Pickup)?0x99d9adu:0x70db92u;
  return (argb&0xff000000u)|rgb;
}
}
