// Small native-cadence ports. No HUD, captures, presentation polling or logging.
#include "pdz_gameplay_features.h"
#include "pdz_guest_access.h"
#include "pdz_locktopus_mouse.h"
#include "pdz_weapon_timing.h"
#include "pdz_weapon_accuracy.h"
#include "pdz_npc_damage_math.h"
#include "pdz_door_autoclose.h"
#include "pdz_movement_math.h"
#include "pdz_ui_mouse.h"
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/input/mnk/mnk_input_driver.h>
#include <atomic>
#include <chrono>
#include <mutex>

REXCVAR_DEFINE_DOUBLE(pdz_weapon_action_speed,1.,"Gameplay","Local reload/draw/holster action speed; not firing rate").range(1.,3.);
REXCVAR_DEFINE_BOOL(pdz_weapon_accuracy,false,"Gameplay","Reduce random spread on supported local weapons");
REXCVAR_DEFINE_BOOL(pdz_classic_movement,false,"Gameplay","Classic run ramp and normalized weapon-weight walking");
REXCVAR_DEFINE_BOOL(pdz_unarmed_run_boost,false,"Gameplay","Additional Classic run boost while holstered");
REXCVAR_DEFINE_BOOL(pdz_classic_npc_durability,false,"Gameplay","Optional Classic humanoid NPC health-loss scaling");
REXCVAR_DEFINE_DOUBLE(pdz_npc_health_scale,.5,"Gameplay","Effective humanoid NPC health fraction").range(.25,1.);
REXCVAR_DEFINE_BOOL(pdz_disable_warehouse_door_autoclose,false,"Gameplay","Disable timed close only on seven identified warehouse doors");

namespace {
int64_t Now(){return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
uint32_t Player(const pdz::Guest& g,bool allow_paused=false){
 const auto root=g.Pointer(0x82E35468,0x3BC);
 const auto p=root?g.Pointer(root+0x3B8,0x2000):0;
 return p&&g.Word(p)==0x820C93A0&&(allow_paused||!g.base[p+0x16A3])?p:0;
}
std::mutex puzzle_mutex;
pdz::LocktopusMouse puzzle_mouse;
std::atomic<int64_t> puzzle_until{0};
bool PuzzleEligible(const pdz::Guest& g,uint32_t puzzle,double seconds,bool captured){
 if(captured||!std::isfinite(seconds)||seconds<=0||seconds>.25||!g.Access(puzzle,160)||
    g.Word(puzzle)!=0x820CEBE0||g.Word(puzzle+32)!=1)return false;
 const auto p=Player(g,true),item=g.Pointer(puzzle+4,96);
 // The active native puzzle sets the pause-like player flag. Advancing
 // native simulation, exact puzzle state and owner establish this exception.
 return p&&item&&g.Word(item+92)==p;
}
double ActionRate(const pdz::Guest& g,uint32_t state,uint32_t action,double original){
 const auto speed=rex::cvar::Query<double>("pdz_weapon_action_speed");
 if(speed==1||!pdz::IsFastWeaponAction(action)||!g.Access(state,32))return original;
 const auto item=g.Pointer(state+28,96),p=Player(g);
 return item&&p&&g.Word(item+92)==p?pdz::WeaponActionRate(action,original,speed):original;
}
bool AllowDoorClose(const pdz::Guest& g,uint32_t door){
 if(!rex::cvar::Query<bool>("pdz_disable_warehouse_door_autoclose")||!g.Access(door,88)||g.Word(door)!=0x820C3E00)return true;
 const auto def=g.Pointer(door+84,212);
 if(!def||g.base[def+141]!=1)return true;
 const auto name=pdz::doors::TimedDoorModel({g.Word(def+4),g.Word(def+8),g.Word(def+12)});
 if(name.empty())return true;
 const auto model=g.Pointer(def+188,name.size()+1);
 return !model||std::string_view(reinterpret_cast<const char*>(g.base+model),name.size())!=name||g.base[model+name.size()]!=0;
}
struct ActionContext{uint32_t state=0,action=0;};
thread_local ActionContext action_context;
struct ActionScope{ActionContext old;ActionScope(uint32_t state,uint32_t action):old(action_context){action_context={state,action};}~ActionScope(){action_context=old;}};
}
bool PDZ_LocktopusInputActive(){const auto until=puzzle_until.load(std::memory_order_relaxed);return until>0&&Now()<until;}
void PDZ_ResetLocktopusIfInactive(uint8_t* base,uint32_t puzzle){
 const pdz::Guest g{base};
 if(g.Access(puzzle,36)&&g.Word(puzzle+32)==1)return;
 std::lock_guard lock(puzzle_mutex);puzzle_mouse.Reset();puzzle_until.store(0,std::memory_order_relaxed);
}
void PDZ_ApplyLocktopusMouse(uint8_t* base,uint32_t puzzle,double& x,double& y,double seconds){
 double total_x=0,total_y=0;uint64_t epoch=0;
 const bool mouse_captured=rex::input::mnk::ReadCapturedMouseTotals(total_x,total_y,epoch);
 const auto now=Now();const pdz::Guest g{base};
 const bool eligible=PuzzleEligible(g,puzzle,seconds,pdz::UiMouseCaptured());
 std::lock_guard lock(puzzle_mutex);
 puzzle_until.store(eligible?now+100:0,std::memory_order_relaxed);
 puzzle_mouse.Update(puzzle,epoch,now,eligible&&mouse_captured&&rex::cvar::Query<bool>("pdz_direct_mouse"),total_x,total_y,x,y);
}
double PDZ_ClassicTargetScale(uint8_t* base,uint32_t p,uint32_t input,double seconds,unsigned axis){
 static std::mutex mutex;static pdz::ClassicRunState state;static uint32_t owner=0;static int64_t last=0;static double scale=.8;
 std::lock_guard lock(mutex);const pdz::Guest g{base};
 if(!rex::cvar::Query<bool>("pdz_classic_movement")||axis>1||p!=Player(g)||!p||g.base[p+0x16B9]||!g.Access(input,1188)){
  state={};owner=0;last=0;return 1.;
 }
 if(axis==0){
  const auto now=Now();if(owner!=p||now<last||now-last>250)state={};owner=p;last=now;
  const bool enabled=int32_t(g.Word(input+1152))>=0;
  bool unarmed=true;
  for(auto offset:{4076u,4080u}){const auto item=g.Word(p+offset);if(!item)continue;
   if(!g.Access(item,1104)||g.Word(item+92)!=p){unarmed=false;break;}
   const auto type=g.Pointer(item+8),def=g.Pointer(item+860,1148);
   if(!type||!(g.Word(type)&16)||!def||g.Word(def+1144)){unarmed=false;break;}
  }
  scale=pdz::ClassicRunScale(state,seconds,enabled?g.Float(input+1184):0,enabled?g.Float(input+1180):0,
      unarmed&&rex::cvar::Query<bool>("pdz_unarmed_run_boost"));
 }
 return scale;
}
double PDZ_ClassicNpcHealthLoss(uint8_t* base,uint32_t character,double original){
 if(!rex::cvar::Query<bool>("pdz_classic_npc_durability"))return original;
 const pdz::Guest g{base};const auto table=g.Pointer(character,816);
 if(table<0x82000000||table>0x821FFFFF-816||!pdz::IsClassicNpcHealthPath(g.Word(table+812),g.Word(table+332)))return original;
 return pdz::ClassicNpcHealthLoss(original,true,rex::cvar::Query<double>("pdz_npc_health_scale"));
}
void PDZ_AdjustWeaponSpread(uint8_t* base, uint32_t player, uint32_t definition, double& spread) {
  if (!rex::cvar::Query<bool>("pdz_weapon_accuracy")) return;
  const pdz::Guest g{base};
  if (!player || player != Player(g) || !g.Access(definition, 1148)) return;
  for (const uint32_t slot : {4076u, 4080u}) {
    const auto item = g.Pointer(player + slot, 864);
    if (item && g.Word(item + 92) == player && g.Word(item + 860) == definition) {
      spread = pdz::accuracy::Spread(spread, true, g.Word(definition + 1144));
      return;
    }
  }
}
#ifndef PDZ_GAMEPLAY_FEATURES_TEST
REX_EXTERN(__imp__sub_82234558);REX_EXTERN(__imp__sub_82234B60);REX_EXTERN(__imp__sub_82234C08);
REX_HOOK_RAW(sub_82234558){ActionScope scope(ctx.r3.u32,ctx.r4.u32);__imp__sub_82234558(ctx,base);}
REX_HOOK_RAW(sub_82234B60){ActionScope scope(ctx.r3.u32,ctx.r4.u32);__imp__sub_82234B60(ctx,base);}
REX_HOOK_RAW(sub_82234C08){
 const auto call=ctx.lr;const auto state=ctx.r3.u32,rate=ctx.r7.u32,stack=ctx.r1.u32;
 __imp__sub_82234C08(ctx,base);
 const pdz::Guest g{base};
 if((call==0x822346D8||call==0x82234BB4)&&action_context.state==state&&rate==stack+88&&g.Access(rate,4,true))
  g.StoreFloat(rate,float(ActionRate(g,state,action_context.action,g.Float(rate))));
}
REX_EXTERN(__imp__sub_82553640);
REX_HOOK_RAW(sub_82553640){if(ctx.lr!=0x82552714||AllowDoorClose(pdz::Guest{base},ctx.r3.u32))__imp__sub_82553640(ctx,base);}
REX_EXTERN(__imp__sub_8253ECE8);
REX_HOOK_RAW(sub_8253ECE8){
 const auto call=ctx.lr;const auto p=ctx.r3.u32;
 __imp__sub_8253ECE8(ctx,base);
 if(call==0x8259EC3C&&rex::cvar::Query<bool>("pdz_classic_movement")){
  const pdz::Guest g{base};
  if(p&&p==Player(g)&&!base[p+0x16B9])ctx.f1.f64=pdz::ClassicEquipmentFactor(ctx.f1.f64,true);
 }
}
#endif
