// Isolated ports from the published build. No presentation-loop work, diagnostic
// observers, heap caches or logging. Disabled features return before guest reads.
#include "pdz_restored.h"
#include "pdz_guest_access.h"
#include "pdz_dodge_roll_math.h"
#include "pdz_movement_math.h"
#include "pdz_sway.h"
#include <rex/cvar.h>
#include <rex/hook.h>
REXCVAR_DEFINE_BOOL(pdz_dodge_roll,false,"Gameplay","Dodge fatigue: fixed1.6/1.3/1.0 tiers and3.5s recovery");
REXCVAR_DEFINE_DOUBLE(pdz_weapon_bob_amount,1.,"View","Procedural weapon translation amplitude;1 is native").range(0.,1.);
REXCVAR_DEFINE_DOUBLE(pdz_viewmodel_horizontal_shift,0.,"View","Weapon visual horizontal offset").range(-.5,.5);
REXCVAR_DEFINE_DOUBLE(pdz_viewmodel_vertical_shift,0.,"View","Weapon visual vertical offset").range(-.5,.5);
REX_EXTERN(sub_821E4578);
namespace {
bool Local(const pdz::Guest& g,uint32_t p){
 const auto r=g.ReadPointer(0x82E35468,0x3BC);
 return r&&g.Word(r.Address()+0x3B8)==p&&g.Access(p,0x2010)&&g.Word(p)==0x820C93A0&&!g.base[p+0x16A3]&&!g.base[p+0x16B9];
}
thread_local pdz::DodgeRollFatigue fatigue;
thread_local uint32_t fatigue_owner=0,fatigue_config=0;
bool RollPhase(const pdz::Guest& g,uint32_t p,uint32_t config,uint32_t& descriptor,double& phase,bool owner_valid=false){
 if(!owner_valid&&!Local(g,p))return false;auto* base=g.base;
 const auto body=g.ReadPointer(p+228,408);
 if(!body||g.Word(body.Address())!=0x820CC6B0||body.Address()+16!=config)return false;
 const auto manager=g.ReadPointer(p+72,8),data=manager.Follow(4,48),desc=data.Follow(44,12);
 if(!desc||!pdz::IsDodgeRollAnimation(g.Word(desc.Address()+8)))return false;
 descriptor=desc.Address();
 // Native lookup is a verified leaf. Start fresh validation after guest re-entry;
 // never carry a readable-region snapshot over that boundary.
 PPCContext lookup{};lookup.r3.u32=data.Address()+12;lookup.r4.u32=0;sub_821E4578(lookup,base);
 const pdz::Guest after{base};const auto slot=lookup.r3.u32;
 if(!after.Access(slot,248)||after.Word(slot+244)!=descriptor)return false;
 phase=after.Float(slot+164);return std::isfinite(phase)&&phase>=0&&phase<=1;
}
void Owner(uint32_t p,uint32_t config){if(p!=fatigue_owner||config!=fatigue_config){fatigue.Reset();fatigue_owner=p;fatigue_config=config;}}

}
void PDZ_RestoreBob(uint8_t* base,uint32_t p,uint32_t parameters,double& x,double& y){
 const auto amount=REXCVAR_GET(pdz_weapon_bob_amount);
 const double dx=REXCVAR_GET(pdz_viewmodel_horizontal_shift),dy=REXCVAR_GET(pdz_viewmodel_vertical_shift);
 if(amount==1&&dx==0&&dy==0)return;
 pdz::Guest::ReadCache reads;const pdz::Guest g{base,&reads};if(!Local(g,p)||!g.Access(parameters,56))return;
 const auto scale=[&](double value,double neutral){return std::isfinite(value)&&std::isfinite(neutral)&&std::isfinite(amount)&&amount>=0&&amount<=1?neutral+(value-neutral)*amount:value;};
 x=scale(x,-g.Float(parameters+44));y=scale(y,-g.Float(parameters+48));
 // Local translation at 825A40AC, after bob. Never feed these offsets
 // into the angle inputs at 825A3DA0 or the gameplay aiming ray.
 if(std::isfinite(dx)&&std::abs(dx)<=.5)x+=60.*dx;
 if(std::isfinite(dy)&&std::abs(dy)<=.5)y+=60.*dy;
}
void PDZ_RestoreViewmodel(uint8_t* base,uint32_t p,double& vertical,double& horizontal){
 if(pdz::sway::settings_generation.load(std::memory_order_relaxed)&pdz::sway::kWeaponPose)
  pdz::sway::AdjustViewmodel(base,p,vertical,horizontal);
}
void PDZ_RestoreDodgeObserve(uint8_t* base,uint32_t p,uint32_t config,double dt){
 if(!REXCVAR_GET(pdz_dodge_roll)){
  // Reset once on disable, not on every unrelated actor callback.
  if(fatigue_owner){fatigue.Reset();fatigue_owner=0;fatigue_config=0;}
  return;
 }
 if(!std::isfinite(dt)||dt<=0||dt>.25)return;
 pdz::Guest::ReadCache reads;const pdz::Guest g{base,&reads};const auto root=g.ReadPointer(0x82E35468,0x3BC);
 // This native route also services other actors. They must never reset the
 // local player's tiers. Pausing freezes the simulation clock, not recovery.
 if(!root||g.Word(root.Address()+0x3B8)!=p)return;
 if(!g.Access(p,0x2010)||g.Word(p)!=0x820C93A0||g.base[p+0x16B9]){fatigue.Reset();fatigue_owner=0;return;}
 if(g.base[p+0x16A3])return;
 Owner(p,config);uint32_t desc=0;double phase=0;const bool rolling=RollPhase(g,p,config,desc,phase,true);
 fatigue.Observe(dt,rolling,phase,desc);
}
double PDZ_RestoreDodgeVelocity(uint8_t* base,uint32_t p,uint32_t config,double dt,double& x,double& z){
 if(!REXCVAR_GET(pdz_dodge_roll)||!std::isfinite(dt)||dt<=0||dt>.25||!std::isfinite(x)||!std::isfinite(z)||std::hypot(x*dt,z*dt)>500)return 1;
 pdz::Guest::ReadCache reads;const pdz::Guest g{base,&reads};uint32_t desc=0;double phase=0;if(!RollPhase(g,p,config,desc,phase))return 1;
 Owner(p,config);fatigue.Observe(0,true,phase,desc);const double scale=pdz::DodgeRollScale(true,phase,fatigue.strength);
 if(scale==1)return 1;
 const double original_x=x*dt,original_z=z*dt;
 const double delta_x=double(float(original_x*scale)),delta_z=double(float(original_z*scale));
 if(delta_x==original_x&&delta_z==original_z)return 1;
 const double applied=std::abs(original_x)>=std::abs(original_z)?delta_x/original_x:delta_z/original_z;
 if(!std::isfinite(applied)||applied<1||applied>3.11)return 1;
 x*=applied;z*=applied;return applied;
}
