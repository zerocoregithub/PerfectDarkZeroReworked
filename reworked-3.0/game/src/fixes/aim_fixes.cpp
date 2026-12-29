#include "../pdz_sway.h"
// aim_fixes.cpp - where a shot goes: auto-aim's bend and the weapon's spread (Rare's bugs from
// PerfectDarkZeroRestored (MIT)).
//
// The weapon aim (sub_822397C8) divides its screen point by 1 - zoom, but auto-aim projects the bent point with the
// zoomed field of view already restored, so a bent zoomed shot lands 1 / (1 - zoom) times as far from the crosshair.
//
// Its caller limits the spread to the stance's maximum only after the shot, so the first shot after standing up or
// leaving the zoom still has the old stance's.
#include <algorithm>
#include <cstdint>

#include <rex/cvar.h>
#include <rex/hook.h>

#include "../guest_memory.h"
#include "../mouse/mouse_look.h"

REXCVAR_DEFINE_BOOL(pdz_fix_autoaim_zoom_bend, true, "Gameplay",
                    "Zoomed shots bent by auto-aim land on the target instead of overshooting it")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);
REXCVAR_DEFINE_BOOL(pdz_fix_spread_cap_order, true, "Gameplay",
                    "A shot's spread never exceeds the maximum of the stance it is fired from")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REX_EXTERN(__imp__sub_822397C8); // shot direction (player, screen point, weapon record, ..., f2 spread)
REX_EXTERN(sub_8259AA60);        // zoomed in (player)

namespace
{
  using namespace guest;

  constexpr uint32_t kWeaponAimReturn = 0x82578860;
  constexpr uint32_t kPlayerZoom = 0x1A9C;
  constexpr uint32_t kPlayerBentPoint = 0x1F58;
  constexpr uint32_t kPlayerReticle = 0x1F60 + 0x30;
  constexpr uint32_t kPlayerCrouch = 5764; // < 0 = crouched
  constexpr uint32_t kRecordSpread = 189;  // byte
  constexpr uint32_t kRecordZooms = 228;   // byte

  // The share of auto-aim's bend the shot keeps.
  float BendScale(const uint8_t *base, uint32_t player)
  {
    if (pdz::assist::Block(const_cast<uint8_t*>(base),player)||(!pdz::assist::enabled.load(std::memory_order_relaxed)&&pdz::mouse::AutoAimOff(player)))
    {
      return 0.0f;
    }
    const float zoom = LoadF(base, player + kPlayerZoom);
    return REXCVAR_GET(pdz_fix_autoaim_zoom_bend) && zoom > 0.0f && zoom < 1.0f ? 1.0f - zoom : 1.0f;
  }

  // As sub_825787F0 computes it after the shot (82578860-8257894C).
  float SpreadLimit(PPCContext &ctx, uint8_t *base, uint32_t player, uint32_t record)
  {
    rex::CallFrame frame(ctx);
    frame.ctx.r3.u64 = player;
    sub_8259AA60(frame.ctx, base);
    const bool zoomed = (frame.ctx.r3.u32 & 0xFF) && base[record + kRecordZooms];
    const bool crouched = LoadF(base, player + kPlayerCrouch) < 0.0f;
    const float stance = zoomed ? (crouched ? 0.5f : 0.75f) : (crouched ? 1.0f : 1.5f);
    return float(base[record + kRecordSpread]) * stance / 300.0f;
  }
} // namespace

REX_HOOK_RAW(sub_822397C8)
{
  if (uint32_t(ctx.lr) != kWeaponAimReturn)
  {
    __imp__sub_822397C8(ctx, base);
    return;
  }
  const uint32_t player = ctx.r3.u32;
  const uint32_t point = ctx.r4.u32;
  if (REXCVAR_GET(pdz_fix_spread_cap_order))
  {
    ctx.f2.f64 = std::min(ctx.f2.f64, double(SpreadLimit(ctx, base, player, ctx.r5.u32)));
  }
  const float scale = point == player + kPlayerBentPoint ? BendScale(base, player) : 1.0f;
  if (scale == 1.0f)
  {
    __imp__sub_822397C8(ctx, base);
    return;
  }
  uint32_t saved[2];
  for (uint32_t i = 0; i < 2; ++i)
  {
    const uint32_t at = point + i * 4;
    saved[i] = Load32(base, at);
    const float reticle = LoadF(base, player + kPlayerReticle + i * 4);
    StoreF(base, at, reticle + (LoadF(base, at) - reticle) * scale);
  }
  __imp__sub_822397C8(ctx, base);
  Store32(base, point, saved[0]);
  Store32(base, point + 4, saved[1]);
}
