// The native controller conditioner owns camera input and advances sway once.
#include "pdz_input.h"
#include "pdz_gameplay_features.h"
#include "pdz_guest_access.h"
#include "pdz_ui_mouse.h"
#include "pdz_camspy_mouse.h"
#include "pdz_sway.h"
#include "game_cvars.h"
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/input/mnk/mnk_input_driver.h>
#include <rex/memory/utils.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#if defined(_WIN32)
#include <windows.h>
#endif

namespace {
using Guest=pdz::Guest;

void Apply(uint8_t* base,uint32_t x,uint32_t y,uint32_t slot,bool ui_captured) {
 if(slot!=4)return; // slots 0-3 are movement, 4 is local player's look.
 const bool gyro=rex::cvar::Query<std::string>("pdz_gyro_mode")!="off";
 const bool modern=gyro||rex::cvar::Query<std::string>("pdz_stick_curve")!="original";
 const auto sway_settings=pdz::sway::settings_generation.load(std::memory_order_relaxed);
 const bool sway_enabled=(sway_settings&pdz::sway::kMotion)!=0;
 if(!modern&&!sway_enabled)return;
 // Reuse read permissions only during this uninterrupted ownership walk.
 // Writes still query afresh; drop the snapshot before input consumers below,
 // which can allocate, lock or yield. No cache survives to another callback.
 Guest::ReadCache reads{};Guest g{base,&reads};
 if(!g.Access(x,4,true)||!g.Access(y,4,true)){
   if(sway_enabled)pdz::sway::Reset();
   return;
 }
 const auto suppress=[&]{g.Store(x,0);g.Store(y,0);};
 const auto reset=[&]{
   PDZ_ControllerTurn(false,false);PDZ_GyroTurn(false,false);
   if(sway_enabled)pdz::sway::Reset();
 };
 if(ui_captured){suppress();reset();return;}

 const auto root=g.Pointer(0x82E35468u,0x3BC);
 const auto player=root?g.Pointer(root+0x3B8,0x2000):0;
 // No fallback to another actor: co-op and loading must never write Joanna
 // through a guessed global when player one's local owner is unavailable.
 const bool owner=player&&g.Word(player)==0x820C93A0u;
 const auto fov=g.Pointer(0x82D68320u,0x540);
 const auto selector=fov?g.Pointer(fov+0x53C,12):0;
 const uint8_t mode=selector?base[selector+11]:0xFF;
 const bool paused=owner&&base[player+0x16A3]!=0;
 uint32_t yaw=0,pitch=0;
 bool yaw_degrees=false,pitch_radians=false;
 const auto yaw_root=owner?g.Pointer(player+0xE4,0x154):0;
 // Cover owns degree-valued player yaw, unlike ordinary actor radians. This
 // restores input routing only, not the historical cover-camera composer.
 if(owner&&mode==0&&!paused&&yaw_root){yaw=yaw_root+0x150;pitch=player+0x1674;}
 else if(owner&&mode==3&&!paused&&base[player+0x16B9]){yaw=player+0x1670;pitch=player+0x1674;yaw_degrees=true;}
 const auto camspy=owner?g.Pointer(player+0x1ECC,1572):0;
 if(camspy&&pdz::CamSpyControlled(g.Word(player),g.Word(camspy),player,
       g.Word(camspy+1536),base[camspy+1571])&&g.Pointer(camspy+1560)){
   yaw=camspy+1380;pitch=camspy+1376;yaw_degrees=true;
 }else if(owner&&(mode==2||mode==4||mode==6)&&(!paused||mode==4)){
   const auto special=g.Pointer(player+0x5C,mode==6?0x3A4:0xE5C);
   if(special){yaw=special+(mode==6?0x3A0:0xE58);pitch=special+(mode==6?0x39C:0xE54);pitch_radians=true;}
 }
 struct Owner {uint32_t player=0,yaw=0,pitch=0;uint8_t mode=0xFF;unsigned stable=0;};
 static thread_local Owner previous;
 const bool valid=owner&&yaw&&pitch&&g.Access(yaw,4,true)&&g.Access(pitch,4,true);
 const bool changed=previous.player!=player||previous.yaw!=yaw||previous.pitch!=pitch||previous.mode!=mode;
 if(changed)previous={player,yaw,pitch,mode,0};
 else if(previous.stable<3)++previous.stable;
 if(valid&&previous.stable<3){reset();if(modern)suppress();return;}

 if(valid){
   constexpr double pi=3.14159265358979323846;
   const auto old_yaw=g.Float(yaw);
   const double old_pitch=g.Float(pitch)*(pitch_radians?180./pi:1.);
   if(!std::isfinite(old_yaw)||!std::isfinite(old_pitch)||std::abs(old_yaw)>10000.||std::abs(old_pitch)>180.){
     previous.stable=0;reset();if(modern)suppress();return;
   }
   double magnification=1.;
   if(fov&&g.Access(0x820EC228u,4)){
     const auto baseline=g.Float(0x820EC228u),live=g.Float(fov+0x440);
     if(std::isfinite(baseline)&&std::isfinite(live)&&baseline>1&&live>.01)
       magnification=std::clamp(double(baseline/live),1.,1000.);
   }
   const auto weapon_zoom=g.Float(player+0x1910);
   const bool aiming=magnification>1.001||(std::isfinite(weapon_zoom)&&weapon_zoom>0&&weapon_zoom<1000);
   g.reads=nullptr;
   const auto motion=PDZ_GyroTurn(aiming);
   const auto stick=PDZ_ControllerTurn(aiming);
   pdz::input::Point turn{motion.x/magnification+stick.x/magnification,
                          motion.y/magnification+stick.y/magnification};
   if(sway_enabled){
     const bool eligible=mode==0&&yaw_root&&yaw==yaw_root+0x150&&
                         !base[player+0x16B9]&&!REXCVAR_GET(pdz_tp_enable);
     const double seconds=PDZ_ControllerTurnSeconds();
     if(modern){
       turn=pdz::sway::Advance(sway_settings,base,player,eligible,turn,seconds);
     }else{
       // Cosmetic sway can also follow native stick input. The native
       // conditioner still owns its turn response and camera integration.
       const auto stick_axis=[&](uint32_t address){
         const double value=std::bit_cast<int32_t>(g.Word(address))/32767.;
         return std::clamp(value,-1.,1.)*180.*seconds;
       };
       pdz::sway::Advance(sway_settings,base,player,eligible,
                          {stick_axis(x),-stick_axis(y)},seconds,false);
       return;
     }
   }
   if(std::isfinite(turn.x)&&std::isfinite(turn.y)){
     const double next_yaw=yaw_degrees?std::remainder(old_yaw-turn.x,360.):old_yaw-turn.x*pi/180.;
     const double next_pitch=std::clamp(old_pitch+turn.y,-90.,90.)*(pitch_radians?pi/180.:1.);
     g.StoreFloat(yaw,float(next_yaw));g.StoreFloat(pitch,float(next_pitch));
   }
   // Original controller output remains native. Only the explicit modern
   // stick path replaces it; raw mouse never erases an original stick input.
   if(modern)suppress();
   return;
 }
 previous.stable=0;reset();

}
}

void PDZ_ApplyControllerLook(uint8_t* base, uint32_t x, uint32_t y, uint32_t slot) {
  Apply(base,x,y,slot,pdz::UiMouseCaptured());
}
