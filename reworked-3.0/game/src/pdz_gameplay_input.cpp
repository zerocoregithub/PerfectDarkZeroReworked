// Guest input cadence only: no presentation-loop polling or diagnostics.
#include "pdz_gameplay_input.h"
#include "game_cvars.h"
void PDZ_SwapShoulder();
#include "pdz_guest_access.h"
#include "pdz_reload_interact.h"
#include "pdz_unarmed_controls.h"
#include "pdz_movement_math.h"
#include "pdz_ui_mouse.h"
#include <rex/cvar.h>
#include <rex/hook.h>
#include <chrono>
#include <atomic>
#include <cstring>
#include <array>
#include <string_view>

REXCVAR_DEFINE_BOOL(pdz_reload_interact,false,"Gameplay","X reloads first; another press can interact during reload");
REXCVAR_DEFINE_BOOL(pdz_hold_y_holster,false,"Gameplay","Hold Y to holster; tap retains native weapon switching");
REXCVAR_DEFINE_BOOL(pdz_modern_movement,false,"Gameplay","Faster walking response without changing maximum speed");
REXCVAR_DEFINE_DOUBLE(pdz_movement_response,4.,"Gameplay","Walking response multiplier").range(1.,8.);
namespace {
uint32_t LocalPlayer(const pdz::Guest& g) {
 const auto root=g.Pointer(0x82E35468,0x3BC);
 const auto player=root?g.Pointer(root+0x3B8,0x2000):0;
 return player&&g.Word(player)==0x820C93A0&&g.base[player+0x16A3]==0?player:0;
}
enum class Equipment { Unknown,Unarmed,Armed };
Equipment Status(const pdz::Guest& g,uint32_t p) {
 for(auto offset:{4076u,4080u}) {
  const auto item=g.Word(p+offset);
  if(!item)continue;
  if(!g.Access(item,1104)||g.Word(item+92)!=p)return Equipment::Unknown;
  const auto type=g.Pointer(item+8);
  const auto def=g.Pointer(item+860,1148);
  if(!type||!(g.Word(type)&16)||!def)return Equipment::Unknown;
  if(g.Word(def+1144))return Equipment::Armed;
 }
 return Equipment::Unarmed;
}
std::atomic<bool> fistInput{};
std::string_view Clip(const pdz::Guest& g,uint32_t descriptor){
 if(!g.Access(descriptor,4))return {};
 const auto text=g.Pointer(descriptor,96);
 if(!text)return {};
 auto start=reinterpret_cast<const char*>(g.base+text);
 auto end=static_cast<const char*>(std::memchr(start,0,96));
 return end?std::string_view(start,size_t(end-start)):std::string_view{};
}
std::string_view WeaponClip(const pdz::Guest& g,uint32_t weapon){
 const auto anim=g.Pointer(weapon+1096,44);
 return anim?Clip(g,g.Word(anim+40)):std::string_view{};
}
thread_local pdz::input::ReloadInteract reload;
thread_local pdz::HolsterHold holster;
struct InputDelivery {
 uint32_t source_packet=0,packet=0;
 std::array<uint8_t,12> previous{};
 bool translated=false;
 void Apply(uint8_t* state,bool rewritten) {
  const uint32_t native=rex::memory::load_and_swap<uint32_t>(state);
  if(!translated&&!rewritten)return;
  if(!translated){packet=native;source_packet=native;translated=true;}
  if(native!=source_packet||std::memcmp(previous.data(),state+4,previous.size())!=0)++packet;
  source_packet=native;
  std::memcpy(previous.data(),state+4,previous.size());
  rex::memory::store_and_swap<uint32_t>(state,packet);
 }
};
thread_local InputDelivery delivery;
double AdjustRetention(const pdz::Guest& g,uint32_t actor,uint64_t call,double original,double seconds=0,double old=0,double target=1) {
 if(call!=0x8259EFAC&&call!=0x8259F068)return original;
 const bool classic=rex::cvar::Query<bool>("pdz_classic_movement");
 if(!classic&&!rex::cvar::Query<bool>("pdz_modern_movement"))return original;
 if(!actor||actor!=LocalPlayer(g)||g.base[actor+0x16B9])return original;
 return classic?pdz::ClassicMovementRetention(original,seconds,call==0x8259EFAC?0:1,old,target)
   :pdz::MovementRetention(original,rex::cvar::Query<double>("pdz_movement_response"));
}
}

REXCVAR_DEFINE_BOOL(pdz_hide_unarmed_hands,false,"Gameplay","Hide resting first-person fists");
REXCVAR_DEFINE_BOOL(pdz_wheel_zoom,false,"Gameplay","Step zoom with the mouse wheel while aiming");
REXCVAR_DEFINE_DOUBLE(pdz_zoom_transition,.08,"Gameplay","Zoom easing in seconds").range(0.,.25);
namespace {
bool Resting(const pdz::Guest& g,uint32_t p){
 if(!p||LocalPlayer(g)!=p||g.base[p+0x16b9]||fistInput.load(std::memory_order_relaxed)||
    REXCVAR_GET(pdz_tp_enable))return false;
 const auto camera=g.Pointer(0x82D68320,0x540);
 const auto view=camera?g.Pointer(camera+0x53c,12):0;
 return view&&!g.base[view+11];
}
}
// Cached bare fists. Inspect active layers only for the unarmed local view.
// Unknown or outgoing actions retain native visibility.
bool PDZ_HideFists(uint8_t* base,uint32_t p){
 if(!REXCVAR_GET(pdz_hide_unarmed_hands))return false;
 pdz::Guest::ReadCache reads;
 pdz::Guest g{base,&reads};
 if(!p||!g.Access(p,4084)||g.Word(p+4076)||g.Word(p+4080)||!Resting(g,p))return false;
 const auto body=g.Pointer(p+72,8);
 if(!body||g.Word(body+4)!=p+5524)return false;
 const auto first=g.Word(p+5536),last=g.Word(p+5544);
 if(!first||last<first||(last-first)%8||(last-first)/8>=256)return false;
 int index=int((last-first)/8);
 bool idle=false;
 for(unsigned count=0;index!=-1&&count<32;++count){
   if(unsigned(index)>=256||first>UINT32_MAX-2048)return false;
   const auto entry=first+8*unsigned(index);
   if(!g.Access(entry,8))return false;
   const auto slot=g.Pointer(entry+4,248);
   if(!slot)return false;
   const auto channel=base[slot];
   if(channel){
     auto name=Clip(g,g.Word(slot+244));
     bool fist=channel==base[p+4112]||channel==base[p+4113]||channel==base[p+4114];
     if(!(fist&&pdz::VerifiedIdleFists(name))&&!pdz::VerifiedUnarmedLocomotion(name,channel))return false;
     idle=true;
   }
   index=int16_t(rex::memory::load_and_swap<uint16_t>(base+entry+2));
 }
 return index==-1&&idle;
}
// The second representation uses a temporary first-person matrix. Only
// verified passive fist tracks can be moved outside the view.
void PDZ_HideFistItem(uint8_t* base,uint32_t p,uint32_t item,uint32_t matrix){
 if(!REXCVAR_GET(pdz_hide_unarmed_hands)||!item)return;
 pdz::Guest::ReadCache reads;
 pdz::Guest g{base,&reads};
 if(!p||!g.Access(p,4084)||(g.Word(p+4076)!=item&&g.Word(p+4080)!=item)||!g.Access(item,1100))return;
 const auto def=g.Pointer(item+860,1148);
 if(!def||g.Word(def+1144)||!Resting(g,p))return;
 const auto anim=g.Pointer(item+1096,44);
 if(!anim||(base[anim+28]&&!(g.Float(anim+32)>=1.f)))return;
 auto clip=Clip(g,g.Word(anim+40));
 if(!clip.starts_with("aid_r1anim_guns_fist_"))return;
 clip.remove_prefix(std::string_view("aid_r1anim_guns_fist_").size());
 if(clip!="idle"&&clip!="idle1"&&clip!="idle2"&&clip!="run"&&clip!="straferight")return;
 if(g.Access(matrix,64,true))g.StoreFloat(matrix+52,1000000.f);
}
#include "pdz_steps.h"
REXCVAR_DEFINE_BOOL(pdz_dpad_zoom,false,"Gameplay","D-pad left and right step scope zoom");
namespace {
std::atomic<unsigned> zoomInput{};
std::atomic<int> wheelSteps{};
std::atomic<int64_t> wheelUntil{};
int64_t Millis(){return std::chrono::duration_cast<std::chrono::milliseconds>(
 std::chrono::steady_clock::now().time_since_epoch()).count();}
bool ZoomWeapon(const pdz::Guest& g,uint32_t p,uint32_t& weapon) {
 if(!p||g.base[p+0x16b9])return false;
 const auto a=g.Word(p+4080),b=g.Word(p+4076);
 weapon=a?a:b;
 if((a&&b&&a!=b)||!g.Access(weapon,1100)||g.Word(weapon+92)!=p)return false;
 const auto camera=g.Pointer(0x82d68320,0x540);
 const auto mode=camera?g.Pointer(camera+0x53c,12):0;
 return mode&&g.base[mode+11]==0;
}
}
bool PDZ_WheelZoom(int delta){
 if(!delta){wheelUntil=0;wheelSteps=0;return false;}
 if(!REXCVAR_GET(pdz_wheel_zoom)||Millis()>=wheelUntil.load()||pdz::UiMouseCaptured())return false;
 wheelSteps.fetch_add(delta>0?1:-1);
 return true;
}
void PDZ_ZoomStep(uint8_t* base,uint32_t p,double dt,bool allowed){
 static thread_local pdz::StepMemory memory;
 const unsigned input=zoomInput.load(std::memory_order_relaxed);
 const bool wheel=REXCVAR_GET(pdz_wheel_zoom);
 static thread_local bool wheelOwns=false;
 const int clicks=wheelSteps.load(std::memory_order_relaxed)?wheelSteps.exchange(0):0;
 if(!allowed||(!input&&!wheel)||!p||!std::isfinite(dt)||dt<=0||dt>.25){
   if(wheelUntil.load(std::memory_order_relaxed))wheelUntil=0;
   wheelOwns=false;memory.zoom.EndGesture();return;
 }
 pdz::Guest::ReadCache reads;
 pdz::Guest g{base,&reads};
 uint32_t gun=0;
 if(LocalPlayer(g)!=p||!ZoomWeapon(g,p,gun)||pdz::UiMouseCaptured()){
   if(wheelUntil.load(std::memory_order_relaxed))wheelUntil=0;
   wheelOwns=false;memory.zoom.EndGesture();return;
 }
 const auto now=wheel?Millis():0;
 const bool same=memory.player==p&&memory.gun==gun&&now<wheelUntil.load();
 if(wheel)wheelUntil=now+120;
 else if(wheelUntil.load(std::memory_order_relaxed))wheelUntil=0;
 if(!same)wheelOwns=false;
 auto& z=memory.Select(p,gun);
 // Merely enabling wheel support must not replace analog trigger pressure.
 if(!input&&!wheelOwns){
   if(!same||!clicks)return;
   const double native=g.Float(p+6816);
   if(!std::isfinite(native))return;
   z.position=std::clamp(native,0.,1.);
   z.stage=std::clamp(int(std::lround(3*z.position)),1,3);
   z.initialized=true;
 }
 if(same&&clicks)wheelOwns=true;
 const auto value=z.Update(true,true,true,(input&4)!=0,(input&8)!=0,0.,dt,
   REXCVAR_GET(pdz_zoom_transition),same?clicks:0);
 g.StoreFloat(p+6816,float(value));
}

// Consume only from the guest gameplay path, outside the device filter lock.
static std::atomic<unsigned> camera_click{0};
void PDZ_QueueCameraClick(unsigned command) { camera_click.store(command,std::memory_order_relaxed); }
static void RouteGameplay(uint8_t* base,uint32_t state,uint32_t user,uint32_t result,bool captured,int64_t now) {
 if(user)return;
 if(result){fistInput=false;PDZ_WheelZoom(0);reload={};zoomInput.store(0,std::memory_order_relaxed);return;}
 // The successful native input import owns this 16-byte output buffer.
 // Do no player, weapon, focus or clock queries for ordinary movement polls.
 auto original=rex::memory::load_and_swap<uint16_t>(base+state+4);
 if(REXCVAR_GET(pdz_hide_unarmed_hands))fistInput.store(base[state+6]>=30||base[state+7]>=30,std::memory_order_relaxed);
 bool stepped=false;
 if(REXCVAR_GET(pdz_dpad_zoom)&&base[state+6]>=30&&!captured&&!pdz::UiMouseCaptured()){
   pdz::Guest::ReadCache reads;
   pdz::Guest g{base,&reads};
   uint32_t gun=0;
   if(ZoomWeapon(g,LocalPlayer(g),gun)){
     zoomInput.store(16u|(original&12u),std::memory_order_relaxed);
     stepped=(original&12u)!=0;
     if(stepped)rex::memory::store_and_swap<uint16_t>(base+state+4,uint16_t(original&~12u));
   }else zoomInput.store(0,std::memory_order_relaxed);
 }else if(zoomInput.load(std::memory_order_relaxed))zoomInput.store(0,std::memory_order_relaxed);
 if(camera_click.load(std::memory_order_relaxed)) {
   const auto command=camera_click.exchange(0,std::memory_order_relaxed);
   const pdz::Guest guest{base};
   const auto root=guest.Pointer(0x82D68320,0x540);
   const auto mode=root?guest.Pointer(root+0x53C,12):0;
   if(mode&&!base[mode+11]&&LocalPlayer(guest)&&!captured&&!pdz::UiMouseCaptured()) {
     if(command==1) REXCVAR_SET(pdz_tp_enable,!REXCVAR_GET(pdz_tp_enable));
     else if(command==2&&REXCVAR_GET(pdz_tp_enable)) PDZ_SwapShoulder();
   }
 }
 if(!(original&0xC000)&&!reload.held&&!reload.pulse_until&&!holster.held&&!holster.pulse_until){
  delivery.Apply(base+state,stepped);
  return;
 }
 const bool x=rex::cvar::Query<bool>("pdz_reload_interact");
 const bool y=rex::cvar::Query<bool>("pdz_hold_y_holster");
 if(!x&&!y){reload={};holster={};delivery.Apply(base+state,stepped);return;}
 const pdz::Guest g{base};
 if(!g.Access(state,16,true)){reload={};holster={};return;}
 if(now<0){
  captured=pdz::UiMouseCaptured();
  now=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
 }
 const auto p=LocalPlayer(g);
 const auto fov=g.Pointer(0x82D68320,0x540);
 const auto mode=fov?g.Pointer(fov+0x53C,12):0;
 const bool active=p&&mode&&base[mode+11]==0&&!captured;
 const bool needs_reload=x&&(original&0x4000)&&!reload.held;
 const bool needs_holster=y&&((original&0x8000)||holster.held);
 const auto equipment=active&&(needs_reload||needs_holster)?Status(g,p):Equipment::Unknown;
 bool known=equipment==Equipment::Unarmed,can_reload=false;
 if(active&&needs_reload&&equipment==Equipment::Armed) {
  const auto other=g.Word(p+4076),primary=g.Word(p+4080),weapon=primary?primary:other;
  // Preserve native dual-wield and unknown gadget decisions.
  if(weapon&&(!other||other==weapon)&&g.Access(weapon,1330)&&g.Word(weapon+92)==p) {
   const auto def=g.Pointer(weapon+860,200);
   if(def) {
    const auto loaded=rex::memory::load_and_swap<uint16_t>(base+weapon+1316);
    const auto capacity=rex::memory::load_and_swap<uint16_t>(base+def+154);
    const auto type=base[def+199];
    const auto pool=g.Word(weapon+1100);
    if(capacity&&capacity<=1000&&type<=15&&(!pool||g.Access(pool,84))) {
     const auto reserve=rex::memory::load_and_swap<uint16_t>(base+(pool?pool+(26+type)*2:weapon+1318));
     known=true;can_reload=loaded<capacity&&reserve>0;
     if(can_reload){
       // A fresh X press can use a door even before the magazine count updates.
       const auto clip=WeaponClip(g,weapon);
       if(clip.starts_with("aid_r1anim_guns_")&&clip.find("reload")!=clip.npos)can_reload=false;
     }
    }
   }
  }
 }
 auto buttons=rex::memory::load_and_swap<uint16_t>(base+state+4);
 buttons=reload.Route(buttons,p,x,active,known,can_reload,now);
 buttons=holster.Route(buttons,y,active&&(equipment!=Equipment::Unknown||(!needs_holster&&now<holster.pulse_until)),equipment==Equipment::Unarmed,p,now);
 rex::memory::store_and_swap<uint16_t>(base+state+4,buttons);
 if(now>=reload.pulse_until)reload.pulse_until=0;
 if(now>=holster.pulse_until)holster.pulse_until=0;
 delivery.Apply(base+state,buttons!=original);
}
#ifndef PDZ_GAMEPLAY_INPUT_TEST
void PDZ_RouteGameplayInput(uint8_t* base,uint32_t state,uint32_t user,uint32_t result) {
 RouteGameplay(base,state,user,result,false,-1);
}
double PDZ_WalkRetention(uint8_t* base,uint32_t actor,uint32_t call,double value,double dt,double v,double divisor,double x,double y) {
 if (divisor == 0.) return value;
 return AdjustRetention(pdz::Guest{base},actor,call,value,dt,v*dt/divisor,call==0x8259EFAC?x:y);
}
#endif
