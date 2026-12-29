#include "generated/default/perfectdarkzerorecomp_init.h"

#include <rex/hook.h>

#include "../game_cvars.h"
#include "patches.h"
#include "memory.h"
#include "../guest_memory.h"

REXCVAR_DEFINE_BOOL(pdz_full_color_threat_vision, false, "GPU",
                    "Keep scene colours in the threat outline pass")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REXCVAR_DEFINE_BOOL(pdz_threat_vivid, false, "GPU",
                    "Boost saturation during full-color threat vision")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REX_EXTERN(__imp__sub_826D9D10);

namespace {
  // TU0 sub_825EAC50 binds the PS created in sub_825E52B0 from 820888E8.
  // Its scene mix is lerp(graded, scene, c2.w), then lerp(result, noise, c1.w).
  // The final mask and both edge colours are independent (tf3, c5-c11).
  // Sub_826D3770 addresses pixel constants at device + 16*(376 + index).
  constexpr uint32_t kThreatDrawReturn = 0x825EB240;
  constexpr uint32_t kThreatShaderSlot = 0x82DA3994 + 8;
  constexpr uint32_t kBoundPixelShader = 12944;
  constexpr uint32_t kNoise = 6032 + 12;
  constexpr uint32_t kScene = 6048 + 12;

  struct OriginalMix {
    uint8_t* device;
    uint32_t noise, scene, red, green, blue, grain;
    uint32_t weights[3];
    bool vivid;
    ~OriginalMix() {
      guest::Store32(device, kNoise, noise);
      guest::Store32(device, kScene, scene);
      if (vivid) {
      for (unsigned i=0;i<3;++i) guest::Store32(device,6032+i*4,weights[i]);
      guest::Store32(device, 6048, red);
      guest::Store32(device, 6052, green);
      guest::Store32(device, 6056, blue);
      guest::Store32(device, 6080, grain);
      device[24] |= 0x40;
      }
      // Requeue the original c0-c3 group for the next draw, preserving
      // any other dirty flags left by the guest's submission.
      device[24] |= 0x80;
    }
  };
}

REX_HOOK_RAW(sub_826D9D10)
{
  if (ctx.lr != kThreatDrawReturn || !REXCVAR_GET(pdz_full_color_threat_vision) ||
      !base || ctx.r4.u32 != 6 || ctx.r5.u32 != 4 || ctx.r7.u32 != 20 ||
      !guest::IsPointer(ctx.r3.u32))
    return __imp__sub_826D9D10(ctx, base);

  auto* device = base + ctx.r3.u32;
  const auto shader = guest::Load32(base, kThreatShaderSlot);
  if (!shader || guest::Load32(device, kBoundPixelShader) != shader ||
      guest::Load32(device, kNoise) != 0x3e4ccccd || guest::Load32(device, kScene) != 0)
    return __imp__sub_826D9D10(ctx, base);

  const OriginalMix restore{device, guest::Load32(device, kNoise), guest::Load32(device, kScene),
      guest::Load32(device,6048),guest::Load32(device,6052),guest::Load32(device,6056),
      guest::Load32(device,6080),
      {guest::Load32(device,6032),guest::Load32(device,6036),guest::Load32(device,6040)},
      REXCVAR_GET(pdz_threat_vivid)};
  guest::StoreF(device, kNoise, 0.f);
  guest::StoreF(device, kScene, 1.f);
  if (restore.vivid) {
    // Pin c1.rgb to luma so the mix is 1.60*scene - 0.60*luma.
    // Neutralize the grade tint and grain, never touch mask or outline colours.
    guest::StoreF(device,6032,.2126f);
    guest::StoreF(device,6036,.7152f);
    guest::StoreF(device,6040,.0722f);
    for (unsigned i=6048;i<=6056;i+=4) guest::StoreF(device,i,1.f);
    guest::StoreF(device,6080,0.f);
    guest::StoreF(device,kScene,1.60f);
    device[24] |= 0x40;
  }
  device[24] |= 0x80;
  __imp__sub_826D9D10(ctx, base);
}

REX_EXTERN(__imp__sub_822074C8);

REX_HOOK_RAW(sub_822074C8)
{
  if (!base || (!REXCVAR_GET(pdz_disable_motion_blur) &&
                !REXCVAR_GET(pdz_disable_depth_of_field)))
  {
    __imp__sub_822074C8(ctx, base);
    return;
  }

  uint8_t *packet = base + ctx.r3.u32;
  const game_patches::ScopedByteOverride motion_blur(
      packet + 728, game_patches::MotionBlurFlag(packet[728]));
  const game_patches::ScopedByteOverride depth_of_field(
      packet + 726, game_patches::DepthOfFieldFlag(packet[726]));
  __imp__sub_822074C8(ctx, base);
}

#include "../pdz_weapon_models.h"

REXCVAR_DEFINE_BOOL(pdz_simplified_weapons, false, "GPU",
                    "Simplify first-person P9P and RCP-90 models on load")
    .lifecycle(rex::cvar::Lifecycle::kHotReload);

REX_EXTERN(__imp__sub_826CB850);
REX_HOOK_RAW(sub_826CB850)
{
  const auto loader = ctx.r3.u32;
  __imp__sub_826CB850(ctx, base);
  if (!base || !REXCVAR_GET(pdz_simplified_weapons)) return;
  pdz::models::Simplify(loader, [base](uint32_t address, uint32_t length, bool write) -> uint8_t* {
    if (!guest::Readable(address, length, write)) return nullptr;
    return base + address + rex::memory::detail::PhysicalHostOffset(address);
  });
}

// TU0 post mode 2 calls 825EAC50. Change only the beam routine's
// local budget, never the global view mode or the detector mask.
#include "../pdz_support_hand.h"
#include "../pdz_guest_access.h"
REXCVAR_DEFINE_BOOL(pdz_p9p_support,false,"View","Use a two-handed grip and curl the trigger fingertip on single pistols");
uint32_t PDZ_ThreatBeamMode(uint8_t* base,uint32_t mode,uint32_t view) {
  if(!mode || view>=4 || !base || !REXCVAR_GET(pdz_full_color_threat_vision))return mode;
  return pdz::grip::BeamMode(mode,guest::Load32(base,0x82e3b800+4*view),
    base[0x82e3b945]!=0 || base[0x82e3b944]!=0,true);
}

// After 824063E8 copies the simulation pose to the next slot, adjust
// just the outgoing hand palette. Never write the gun or its aim ray.
void PDZ_SupportHand(uint8_t* base,uint32_t slot) {
  if(!REXCVAR_GET(pdz_p9p_support)||!base||slot>1||REXCVAR_GET(pdz_tp_enable))return;
  pdz::Guest::ReadCache reads;
  pdz::Guest g{base,&reads};
  const auto root=g.Pointer(0x82e35468,0x3bc);
  const auto p=root?g.Pointer(root+0x3b8,0x2010):0;
  if(!p||g.Word(p)!=0x820c93a0||base[p+0x16a3]||base[p+0x16b9])return;
  const auto a=g.Word(p+4080),b=g.Word(p+4076),gun=a?a:b;
  if((a&&b&&a!=b)||!g.Access(gun,1100)||g.Word(gun+92)!=p)return;
  auto name=[&](uint32_t res)->std::string_view{
    if(!res)return {};
    const auto str=g.Pointer(res,96);
    if(!str)return {};
    auto* begin=reinterpret_cast<const char*>(base+str);
    auto* end=static_cast<const char*>(std::memchr(begin,0,96));
    return end?std::string_view(begin,end-begin):std::string_view{};
  };
  const auto model=g.Pointer(gun+72,4),anim=g.Pointer(gun+1096,44);
  if(!model||!anim||!pdz::grip::Supported(name(g.Word(model)),name(g.Word(anim+40))))return;
  const auto hands=g.Pointer(gun+1080,68);
  if(!hands||hands==model)return;
  const auto res=g.Pointer(hands,16);
  if(!res||g.Word(res+8)!=39||!name(res).starts_with("aid_scenegraph_xenonhands_jo_"))return;
  const auto rig=g.Pointer(res+12,56);
  const auto bones=rig?g.Pointer(rig+52,39*36):0;
  if(!bones)return;
  for(auto [l,r]:pdz::grip::pairs)
    if(g.Word(bones+36*l+32)>>16!=r)return;
  const auto addr=g.Word(hands+60+slot*4),next=g.Word(hands+60+(1-slot)*4);
  using namespace pdz::grip;
  if(!addr||!next||uint64_t(addr)+sizeof(Pose)>UINT32_MAX ||
     (uint64_t(addr)<uint64_t(next)+sizeof(Pose)&&uint64_t(next)<uint64_t(addr)+sizeof(Pose))||
     !g.Access(addr,sizeof(Pose),true))return;
  Pose pose{};
  for(auto [l,r]:pairs)for(unsigned j=0;j<16;++j)pose[r][j]=g.Float(addr+r*64+j*4);
  if(!Support(pose))return;
  for(auto [l,r]:pairs)for(unsigned j=0;j<16;++j)g.StoreFloat(addr+l*64+j*4,pose[l][j]);
  // Alter only the outgoing tip, after copying the original grip to the left.
  const auto joint=bones+36*35;
  if((g.Word(joint+24)>>16)==26 && (g.Word(joint+28)&65535u)==35 &&
     CurlTip(pose,{g.Float(joint+12),g.Float(joint+16),g.Float(joint+20)}))
    for(unsigned j=0;j<16;++j)g.StoreFloat(addr+35*64+j*4,pose[35][j]);
}

REXCVAR_DEFINE_BOOL(pdz_large_menu,false,"View","Enlarge PC Settings list items");

