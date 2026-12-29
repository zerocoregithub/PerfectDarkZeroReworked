#include "pdz_input.h"
#include "game_cvars.h"
#include "pdz_gameplay_input.h"
#include "pdz_gameplay_features.h"


#include "pdz_ui_mouse.h"
#include "pdz_gyro_math.h"

#include <rex/cvar.h>
#include <rex/input/input_system.h>
#include <rex/runtime.h>
#include <rex/input/mnk/mnk_input_driver.h>
#include <rex/memory.h>
#include <rex/memory/utils.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/window.h>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <unordered_map>
#include <string>

REXCVAR_DEFINE_STRING(pdz_reworked_preset,"custom","Gameplay","Reworked preset").allowed({"custom","vanilla","classic","modern"});
REXCVAR_DEFINE_STRING(pdz_stick_curve,"original","Input","Controller look response").allowed({"original","linear","relaxed","wide","extra_wide"});
REXCVAR_DEFINE_DOUBLE(pdz_stick_inner,.08,"Input","Radial look deadzone").range(0.,.4);
REXCVAR_DEFINE_DOUBLE(pdz_stick_outer,.98,"Input","Full-turn stick threshold").range(.5,1.);
REXCVAR_DEFINE_DOUBLE(pdz_stick_yaw,240.,"Input","Horizontal degrees per second").range(30.,720.);
REXCVAR_DEFINE_DOUBLE(pdz_stick_pitch,180.,"Input","Vertical degrees per second").range(30.,720.);
REXCVAR_DEFINE_DOUBLE(pdz_stick_ads,.5,"Input","ADS stick sensitivity multiplier").range(.05,2.);
REXCVAR_DEFINE_DOUBLE(pdz_stick_smoothing,0.,"Input","Optional stick easing seconds").range(0.,.15);
REXCVAR_DEFINE_DOUBLE(pdz_stick_acceleration,0.,"Input","Optional full-tilt turn boost").range(0.,1.);
REXCVAR_DEFINE_BOOL(pdz_stick_invert_y,false,"Input","Invert controller vertical look");
REXCVAR_DEFINE_BOOL(pdz_controller_remap,false,"Input","Apply controller button remapping");
REXCVAR_DEFINE_BOOL(pdz_menu_bindings,false,"Input","Separate keyboard bindings for game menus");
REXCVAR_DEFINE_BOOL(pdz_controller_menu_remap,false,"Input","Separate controller bindings for game menus");
REXCVAR_DEFINE_STRING(pdz_gyro_mode,"off","Input/Gyro","Experimental native motion aiming").allowed({"off","ads","always"});
REXCVAR_DEFINE_BOOL(pdz_gyro_steam_driver,false,"Input/Gyro","Enable native Steam Controller driver at startup (restart required)");
REXCVAR_DEFINE_DOUBLE(pdz_gyro_sensitivity,1.,"Input/Gyro","Degrees of aim per degree of controller motion").range(.1,10.);
REXCVAR_DEFINE_DOUBLE(pdz_gyro_ads,.5,"Input/Gyro","Gyro aiming sensitivity multiplier").range(.05,2.);
REXCVAR_DEFINE_STRING(pdz_gyro_acceleration,"none","Input/Gyro","Motion-speed based gyro acceleration").allowed({"none","linear","relaxed","aggressive","very_aggressive","extremely_aggressive"});
REXCVAR_DEFINE_DOUBLE(pdz_gyro_yaw_scale,1.,"Input/Gyro","Gyro horizontal multiplier").range(.1,3.);
REXCVAR_DEFINE_DOUBLE(pdz_gyro_pitch_scale,1.,"Input/Gyro","Gyro vertical multiplier").range(.1,3.);
REXCVAR_DEFINE_DOUBLE(pdz_gyro_smoothing,.015,"Input/Gyro","Gyro smoothing seconds").range(0.,.15);
REXCVAR_DEFINE_BOOL(pdz_gyro_tiered_smoothing,true,"Input/Gyro","Bypass smoothing for deliberate faster turns");
REXCVAR_DEFINE_DOUBLE(pdz_gyro_smooth_speed,10.,"Input/Gyro","Gyro speed above which smoothing is bypassed").range(1.,100.);
REXCVAR_DEFINE_BOOL(pdz_gyro_rumble_filter,false,"Input/Gyro","Experimental rumble-aware gyro smoothing");
REXCVAR_DEFINE_DOUBLE(pdz_gyro_threshold,.1,"Input/Gyro","Resting motion threshold degrees per second").range(0.,5.);
REXCVAR_DEFINE_INT32(pdz_gyro_axis,0,"Input/Gyro","Horizontal gyro axis: yaw, roll, combined").range(0,2);
REXCVAR_DEFINE_STRING(pdz_gyro_space,"local","Input/Gyro","Gyro coordinate space").allowed({"local","player","world"});
REXCVAR_DEFINE_INT32(pdz_gyro_clutch,-1,"Input/Gyro","Physical button that temporarily disables gyro").range(-1,27);
REXCVAR_DEFINE_INT32(pdz_gyro_enable_input,-1,"Input/Gyro","Hold physical extended input to enable gyro; -1 is ungated").range(-1,27);
REXCVAR_DEFINE_BOOL(pdz_extra_buttons,false,"Input/Gyro","Independent extended controller bindings");
#define EXTRA_BIND(n) REXCVAR_DEFINE_INT32(pdz_extra_##n,-1,"Input/Gyro","Extended physical input destination").range(-1,15)
EXTRA_BIND(r4); EXTRA_BIND(l4); EXTRA_BIND(r5); EXTRA_BIND(l5); EXTRA_BIND(touchpad);
EXTRA_BIND(misc2); EXTRA_BIND(misc3); EXTRA_BIND(misc4); EXTRA_BIND(misc5); EXTRA_BIND(misc6);
EXTRA_BIND(touch1); EXTRA_BIND(touch2);
#undef EXTRA_BIND
REXCVAR_DEFINE_BOOL(pdz_gyro_invert_x,false,"Input/Gyro","Invert horizontal gyro");
REXCVAR_DEFINE_BOOL(pdz_gyro_invert_y,false,"Input/Gyro","Invert vertical gyro");
#define MENU_BIND(n,v) REXCVAR_DEFINE_STRING(pdz_menu_##n,v,"Input/Menu","Game menu navigation")
MENU_BIND(up,"Up"); MENU_BIND(down,"Down"); MENU_BIND(left,"Left"); MENU_BIND(right,"Right");
MENU_BIND(confirm,"Return"); MENU_BIND(cancel,"Backspace"); MENU_BIND(previous,"Q"); MENU_BIND(next,"E");
MENU_BIND(start,"Escape"); MENU_BIND(back,"Tab");
#undef MENU_BIND
#define PAD_BIND(n,v) REXCVAR_DEFINE_INT32(pdz_pad_##n,v,"Input","Controller input destination").range(-1,15)
PAD_BIND(up,0); PAD_BIND(down,1); PAD_BIND(left,2); PAD_BIND(right,3);
PAD_BIND(start,4); PAD_BIND(back,5); PAD_BIND(ls,6); PAD_BIND(rs,7);
PAD_BIND(lb,8); PAD_BIND(rb,9); PAD_BIND(a,10); PAD_BIND(b,11);
PAD_BIND(x,12); PAD_BIND(y,13); PAD_BIND(lt,14); PAD_BIND(rt,15);
#undef PAD_BIND
#define MENU_PAD(n,v) REXCVAR_DEFINE_INT32(pdz_menu_pad_##n,v,"Input/Menu","Controller menu destination").range(-1,15)
MENU_PAD(up,0); MENU_PAD(down,1); MENU_PAD(left,2); MENU_PAD(right,3);
MENU_PAD(start,4); MENU_PAD(back,5); MENU_PAD(ls,6); MENU_PAD(rs,7);
MENU_PAD(lb,8); MENU_PAD(rb,9); MENU_PAD(a,10); MENU_PAD(b,11);
MENU_PAD(x,12); MENU_PAD(y,13); MENU_PAD(lt,14); MENU_PAD(rt,15);
#undef MENU_PAD
// Game-side input policy. The SDK supplies physical provenance/sensor samples;
// this layer owns bindings, activation, calibration and camera-turn conversion.
// The device filter can run on guest polling or UI polling while the overlay is
// open. pad_mutex protects the shared pad/sensor snapshots; SDK calls that take
// its state lock belong outside that mutex. Do not add a reverse lock ordering.
namespace {
using Clock=std::chrono::steady_clock;
thread_local double last_controller_seconds=0;
struct Pad {pdz::input::Point raw;Clock::time_point time;};
struct MotionState {
 rex::input::MotionSample sample;
 std::vector<rex::input::MotionSample> pending;
 uint64_t processed_sample=0,rumble_until=0;
 rex::input::NativeInputCapabilities capabilities;
 Clock::time_point capabilities_time;
 std::array<double,3> bias{};
 pdz::input::GyroRestCalibration rest;
 bool available=false,calibrating=true;
 bool aim_suppressed=true,reset_filter=true;
 pdz::input::GyroSpace orientation;
 pdz::input::Point projected;
 uint64_t orientation_sample=0;
 int orientation_space=0;
 uint16_t buttons=0;
 uint8_t left_trigger=0,right_trigger=0;
 uint64_t extra_buttons=0;
 Clock::time_point time;
 std::string name;
};
std::unordered_map<uint64_t,MotionState> motion_pads;
bool calibrate_gyro=false;
std::mutex pad_mutex;
std::unordered_map<uint64_t,Pad> pads;
struct OverlayState {
 pdz::input::CameraClicks clicks;
 pdz::ui::OverlayPad pad;pdz::ui::OverlayShortcuts shortcuts;Clock::time_point time;
 bool captured=false,drain=false;uint32_t packet=1;
 rex::input::X_INPUT_GAMEPAD previous_output{};
};
std::unordered_map<uint64_t,OverlayState> overlay_pads;
std::atomic<bool> overlay_capture{false};
std::atomic<unsigned> overlay_toggles{0};
int listening=-1;
constexpr const char* pad_names[]={"D-pad up","D-pad down","D-pad left","D-pad right","Start","Back","Left stick click","Right stick click","LB","RB","A","B","X","Y","LT","RT"};
constexpr const char* extra_names[]={"Right rear 1 / R4","Left rear 1 / L4","Right rear 2 / R5","Left rear 2 / L5","Touchpad Click Left","Touchpad Click Right","Left Stick Touch","Right Stick Touch","Left Grip Touch","Right Grip Touch","Touchpad Touch Left","Touchpad Touch Right"};
constexpr const char* generic_extra_names[]={"Right rear 1","Left rear 1","Right rear 2","Left rear 2","Touchpad Click","Extra button 2","Extra button 3","Extra button 4","Extra button 5","Extra button 6","Touchpad 1 Contact","Touchpad 2 Contact"};
constexpr const char* extra_flags[]={"pdz_extra_r4","pdz_extra_l4","pdz_extra_r5","pdz_extra_l5","pdz_extra_touchpad","pdz_extra_misc2","pdz_extra_misc3","pdz_extra_misc4","pdz_extra_misc5","pdz_extra_misc6","pdz_extra_touch1","pdz_extra_touch2"};
constexpr const char* pad_flags[]={"pdz_pad_up","pdz_pad_down","pdz_pad_left","pdz_pad_right","pdz_pad_start","pdz_pad_back","pdz_pad_ls","pdz_pad_rs","pdz_pad_lb","pdz_pad_rb","pdz_pad_a","pdz_pad_b","pdz_pad_x","pdz_pad_y","pdz_pad_lt","pdz_pad_rt"};
constexpr const char* menu_pad_flags[]={"pdz_menu_pad_up","pdz_menu_pad_down","pdz_menu_pad_left","pdz_menu_pad_right","pdz_menu_pad_start","pdz_menu_pad_back","pdz_menu_pad_ls","pdz_menu_pad_rs","pdz_menu_pad_lb","pdz_menu_pad_rb","pdz_menu_pad_a","pdz_menu_pad_b","pdz_menu_pad_x","pdz_menu_pad_y","pdz_menu_pad_lt","pdz_menu_pad_rt"};
}
bool PDZ_GameMenuActive() {
   if(pdz::UiMouseCaptured()) return false;
   if(PDZ_LocktopusInputActive())return false;
   auto* runtime=rex::Runtime::instance();auto* base=runtime?runtime->virtual_membase():nullptr;
   if(!base) return false;
   const auto readable=[base](uint32_t p,size_t n=4) {
     if(p<0x10000u || p>UINT32_MAX-n) return false;
     auto access=rex::memory::PageAccess::kNoAccess;
     return rex::memory::QueryProtect(base+p,n,access)&&access!=rex::memory::PageAccess::kNoAccess;
   };
   const auto word=[base](uint32_t p){return rex::memory::load_and_swap<uint32_t>(base+p);};
   if(!readable(0x82E35468u)) return false;
   const auto root=word(0x82E35468u);
   if(!root) return true; // Front end: no local player.
   if(root>UINT32_MAX-0x3BCu || !readable(root+0x3B8u)) return false;
   const auto player=word(root+0x3B8u);
   if(!player) return true;
   if(!readable(player,0x2000u)||word(player)!=0x820C93A0u) return false;
   // Special cameras also set the pause-like player flag. Keep gameplay binds there.
   const auto fov=readable(0x82D68320u)?word(0x82D68320u):0;
   const auto mode=fov&&fov<=UINT32_MAX-0x540u&&readable(fov+0x53Cu)?word(fov+0x53Cu):0;
   if(mode&&mode<=UINT32_MAX-12u&&readable(mode+11u,1)&&base[mode+11u]==4) return false;
   return base[player+0x16A3u]!=0;
}
void PDZ_RegisterGyroBinding() {
 rex::ui::RegisterBind("bind_recalibrate_gyro", "F5", "Recalibrate gyro at rest", [] {
   std::lock_guard lock(pad_mutex);
   calibrate_gyro=true;
 });
}
void PDZ_InitializeInput() {
 auto* rt=rex::Runtime::instance();
 auto* system=rt?dynamic_cast<rex::input::InputSystem*>(rt->input_system()):nullptr;
 if(!system) return;
 rex::input::mnk::SetMenuNavigationCallback([] {
   return rex::cvar::Query<bool>("pdz_menu_bindings")&&PDZ_GameMenuActive();
 });
 system->SetDeviceFilter([system](uint32_t user,const rex::input::DeviceInfo& info,rex::input::X_INPUT_STATE& state) {
   if(user!=0||info.synthetic) return;
   rex::input::NativeInputCapabilities capabilities;
   Clock::time_point capabilities_time;
   {std::lock_guard lock(pad_mutex);if(auto it=motion_pads.find(uint64_t(info.id));it!=motion_pads.end()){capabilities=it->second.capabilities;capabilities_time=it->second.capabilities_time;}}
   if(Clock::now()-capabilities_time>std::chrono::seconds(1)){
     capabilities=system->GetDeviceNativeCapabilities(info.id);capabilities_time=Clock::now();
   }
   rex::input::MotionSample motion;
   std::vector<rex::input::MotionSample> motion_samples;
   const bool motion_enabled=rex::cvar::Query<std::string>("pdz_gyro_mode")!="off";
   const bool available=motion_enabled&&system->GetDeviceMotion(info.id,motion);
   uint64_t processed=0;
   bool previous_click=false;
   {std::lock_guard lock(pad_mutex);if(auto it=motion_pads.find(uint64_t(info.id));it!=motion_pads.end()){previous_click=(it->second.buttons&0xc0)!=0;processed=it->second.calibrating?std::min(it->second.processed_sample,it->second.rest.last):it->second.processed_sample;}}
   if(available)system->GetDeviceMotionSamples(info.id,processed,motion_samples);
   const uint16_t physical_buttons=state.gamepad.buttons;
   const uint8_t physical_lt=state.gamepad.left_trigger,physical_rt=state.gamepad.right_trigger;
   const uint64_t extra_buttons=system->GetDeviceExtraButtons(info.id);
   // Do not scan guest menu/player pages on every pad poll when separate
   // menu remapping is disabled.
   const bool separate=rex::cvar::Query<bool>("pdz_controller_menu_remap")&&PDZ_GameMenuActive();
   if((physical_buttons&0xc0)||previous_click) {
     const bool allowed=!separate&&!overlay_capture.load()&&system->IsGameInputActive()&&!pdz::UiMouseCaptured();
     const bool third=REXCVAR_GET(pdz_tp_enable);
     uint16_t bits=physical_buttons;
     std::lock_guard lock(pad_mutex);
     const auto command=overlay_pads[uint64_t(info.id)].clicks.Filter(bits,allowed,third);
     state.gamepad.buttons=bits;
     if(command)PDZ_QueueCameraClick(command);
   }
   if(separate||rex::cvar::Query<bool>("pdz_controller_remap")) {
     // Select directly from physical input; never cascade two remaps.
     const auto& flags=separate?menu_pad_flags:pad_flags;
     std::array<int,16> map;for(int i=0;i<16;++i) map[i]=rex::cvar::Query<int32_t>(flags[i]);
     auto& g=state.gamepad;
     const auto mapped=pdz::input::Remap({uint16_t(g.buttons),g.left_trigger,g.right_trigger},map);
     g.buttons=mapped.bits;g.left_trigger=mapped.lt;g.right_trigger=mapped.rt;
   }
   if(rex::cvar::Query<bool>("pdz_extra_buttons"))for(int i=0;i<int(std::size(extra_flags));++i)if(extra_buttons&(uint64_t(1)<<(16+i))){
     const int target=rex::cvar::Query<int32_t>(extra_flags[i]);
     if(target>=0&&target<14)state.gamepad.buttons=uint16_t(state.gamepad.buttons)|pdz::input::masks[target];
     else if(target==14)state.gamepad.left_trigger=255;
     else if(target==15)state.gamepad.right_trigger=255;
   }
   const bool suppress_aim=!available||overlay_capture.load()||!system->IsGameInputActive();
   std::lock_guard lock(pad_mutex);
   // Deferred Menu/View taps and release guards can change output without a
   // new hardware packet. Keep the guest's change counter truthful.
   auto& overlay=overlay_pads[uint64_t(info.id)];const auto& out=state.gamepad;const auto& old=overlay.previous_output;
   if(out.buttons!=old.buttons||out.left_trigger!=old.left_trigger||out.right_trigger!=old.right_trigger||
      out.thumb_lx!=old.thumb_lx||out.thumb_ly!=old.thumb_ly||out.thumb_rx!=old.thumb_rx||out.thumb_ry!=old.thumb_ry)++overlay.packet;
   overlay.previous_output=out;state.packet_number=overlay.packet;
   pads[uint64_t(info.id)]={{int16_t(state.gamepad.thumb_rx)/32767.,int16_t(state.gamepad.thumb_ry)/32767.},Clock::now()};
   auto& sensor=motion_pads[uint64_t(info.id)];
   sensor.capabilities=capabilities;sensor.capabilities_time=capabilities_time;
   sensor.sample=motion;sensor.available=available;sensor.time=Clock::now();
   sensor.pending=std::move(motion_samples);
   sensor.buttons=physical_buttons;sensor.extra_buttons=extra_buttons;
   sensor.left_trigger=physical_lt;sensor.right_trigger=physical_rt;
   if(available&&calibrate_gyro){sensor.calibrating=true;sensor.rest={};calibrate_gyro=false;}
   if(!available&&sensor.calibrating)sensor.rest={};
   if(sensor.calibrating){
     for(const auto& sample:sensor.pending){
       if(sample.timestamp_ns<=sensor.rest.last)continue;
       if(sensor.rest.Observe(sample.timestamp_ns,{sample.pitch,sample.yaw,sample.roll},sensor.bias)){
         sensor.calibrating=false;
         sensor.orientation.Reset();sensor.orientation_sample=0;
         sensor.aim_suppressed=true;
         break;
       }
     }
   }

   if(suppress_aim||sensor.aim_suppressed){
     sensor.reset_filter=true;
     sensor.processed_sample=std::max(sensor.processed_sample,motion.timestamp_ns);
     sensor.pending.clear();
   }
   sensor.aim_suppressed=suppress_aim;
 });
}
pdz::input::Point PDZ_GyroTurn(bool aiming, bool allowed) {
 // Integrate each monotonically stamped sensor sample once. UI/guest polls can
 // observe the same SDK history; processed_sample is the consumption watermark.
 // This path deliberately does not use the stick curve or stick sensitivity.
 static thread_local auto previous=Clock::time_point{};
 static thread_local uint64_t device=0;
 static thread_local pdz::input::GyroFilter filter;
 const auto now=Clock::now();
 const double dt=previous==Clock::time_point{}?0:std::chrono::duration<double>(now-previous).count();previous=now;
 const auto mode=rex::cvar::Query<std::string>("pdz_gyro_mode");
 const bool captured=pdz::UiMouseCaptured(); // SDK lock must precede pad_mutex.
 std::lock_guard lock(pad_mutex);
 MotionState* selected=nullptr;uint64_t id=0;
 for(auto it=motion_pads.begin();it!=motion_pads.end();) {
   if(now-it->second.time>std::chrono::milliseconds(100)){it=motion_pads.erase(it);continue;}
   if(it->second.available&&(!selected||it->first<id)){selected=&it->second;id=it->first;}
   ++it;
 }
 const int clutch=rex::cvar::Query<int32_t>("pdz_gyro_clutch");
 const int enable_input=rex::cvar::Query<int32_t>("pdz_gyro_enable_input");
 const bool unavailable_gate=selected&&enable_input>=16&&enable_input<64&&!(selected->capabilities.extra_buttons&(uint64_t(1)<<enable_input));
 const pdz::input::Buttons physical=selected?pdz::input::Buttons{selected->buttons,selected->left_trigger,selected->right_trigger}:pdz::input::Buttons{};
 const bool activation_held=selected&&(enable_input<0||unavailable_gate||pdz::input::PhysicalInputHeld(enable_input,physical,selected->extra_buttons));
 const bool clutch_held=selected&&pdz::input::PhysicalInputHeld(clutch,physical,selected->extra_buttons);
 if(!allowed||mode=="off"||!selected||!selected->sample.timestamp_ns||captured||
    (mode=="ads"&&!aiming)||clutch_held||!activation_held||dt<=0||dt>.1) {
   if(selected){selected->processed_sample=std::max(selected->processed_sample,selected->sample.timestamp_ns);selected->pending.clear();selected->rumble_until=0;}
   filter.Reset();return {};
 }
 if(id!=device){device=id;filter.Reset();selected->processed_sample=selected->sample.timestamp_ns;selected->pending.clear();return {};}
 if(selected->reset_filter){filter.Reset();selected->reset_filter=false;}
 pdz::input::Point total;
 // Read tuning once for the whole sensor batch, outside the per-sample loop.
 if(selected->pending.empty()) return {};
 const auto cfg_space=rex::cvar::Query<std::string>("pdz_gyro_space");
 const auto cfg_rumble_filter=rex::cvar::Query<bool>("pdz_gyro_rumble_filter");
 const auto cfg_tiered_smoothing=rex::cvar::Query<bool>("pdz_gyro_tiered_smoothing");
 const auto cfg_smooth_speed=rex::cvar::Query<double>("pdz_gyro_smooth_speed");
 const auto cfg_smoothing=rex::cvar::Query<double>("pdz_gyro_smoothing");
 const auto cfg_sensitivity=rex::cvar::Query<double>("pdz_gyro_sensitivity");
 const auto cfg_ads=rex::cvar::Query<double>("pdz_gyro_ads");
 const auto cfg_pitch_scale=rex::cvar::Query<double>("pdz_gyro_pitch_scale");
 const auto cfg_yaw_scale=rex::cvar::Query<double>("pdz_gyro_yaw_scale");
 const auto cfg_threshold=rex::cvar::Query<double>("pdz_gyro_threshold");
 const auto cfg_axis=rex::cvar::Query<int32_t>("pdz_gyro_axis");
 const auto cfg_invert_x=rex::cvar::Query<bool>("pdz_gyro_invert_x");
 const auto cfg_invert_y=rex::cvar::Query<bool>("pdz_gyro_invert_y");
 const auto cfg_acceleration=rex::cvar::Query<std::string>("pdz_gyro_acceleration");
 for(const auto& sample:selected->pending) {
 if(sample.timestamp_ns<=selected->processed_sample)continue;
 const double sample_dt=selected->processed_sample?double(sample.timestamp_ns-selected->processed_sample)*1e-9:0.;
 selected->processed_sample=sample.timestamp_ns;
 if(sample_dt<=0||sample_dt>.1){filter.Reset();selected->orientation.Reset();selected->orientation_sample=0;continue;}
 double pitch=sample.pitch-selected->bias[0],yaw=sample.yaw-selected->bias[1],roll=sample.roll-selected->bias[2];
 const auto space_name=cfg_space;
 const int space=space_name=="player"?1:space_name=="world"?2:0;
 if(space!=selected->orientation_space){selected->orientation.Reset();selected->orientation_sample=0;selected->orientation_space=space;filter.Reset();}
 if(space){
   if(!sample.accel_timestamp_ns||std::abs(double(sample.timestamp_ns)-double(sample.accel_timestamp_ns))>100000000.){
     selected->orientation.Reset();selected->orientation_sample=0;filter.Reset();continue;
   }
   if(sample.timestamp_ns!=selected->orientation_sample){
     const double sensor_dt=selected->orientation_sample&&sample.timestamp_ns>selected->orientation_sample?double(sample.timestamp_ns-selected->orientation_sample)*1e-9:sample_dt;
     selected->projected=selected->orientation.Project(pitch,yaw,roll,sample.accel_x,sample.accel_y,sample.accel_z,sensor_dt,space);
     selected->orientation_sample=sample.timestamp_ns;
   }
   yaw=selected->projected.x;pitch=selected->projected.y;roll=0;
 }
 if(sample.rumble_strength>0&&sample.timestamp_ns>=sample.rumble_timestamp_ns&&
    sample.timestamp_ns-sample.rumble_timestamp_ns<65535000000ULL)
   selected->rumble_until=sample.timestamp_ns+80000000ULL;
 const bool rumble_filter=cfg_rumble_filter&&sample.timestamp_ns<selected->rumble_until;
 const bool tiered=rumble_filter||cfg_tiered_smoothing;
 const double smooth_speed=cfg_smooth_speed;
 const double normal_smoothing=cfg_smoothing;
 // Only motor activity strengthens smoothing; zero remains a full opt-out.
 const double effective_smoothing=rumble_filter?normal_smoothing*1.5:normal_smoothing;
 const auto turn=filter.Update(pitch,yaw,roll,sample_dt,
   cfg_sensitivity*(aiming?cfg_ads:1.),
   cfg_pitch_scale,cfg_yaw_scale,
   cfg_threshold,effective_smoothing,
   space?0:cfg_axis,cfg_invert_x,cfg_invert_y,cfg_acceleration,
   tiered,rumble_filter?std::max(smooth_speed,50.):smooth_speed);
 total.x+=turn.x;total.y+=turn.y;
 }
 selected->pending.clear();return total;
}
pdz::input::Point PDZ_ControllerTurn(bool aiming, bool allowed) {
 static thread_local auto previous=Clock::time_point{};
 static thread_local pdz::input::Response response;
 const auto now=Clock::now();
 const double dt=previous==Clock::time_point{}?0:std::chrono::duration<double>(now-previous).count();previous=now;
 last_controller_seconds=allowed&&std::isfinite(dt)&&dt>0&&dt<=.1?dt:0;
 const bool use_modern=rex::cvar::Query<std::string>("pdz_stick_curve")!="original"||
     rex::cvar::Query<std::string>("pdz_gyro_mode")!="off";
 if(!allowed||pdz::UiMouseCaptured()||!use_modern||dt<0||dt>.1){response.Reset();return {};}
 pdz::input::Point raw;
 {std::lock_guard lock(pad_mutex);for(auto it=pads.begin();it!=pads.end();) {
   if(now-it->second.time>std::chrono::milliseconds(100)){it=pads.erase(it);continue;}
   if(std::hypot(it->second.raw.x,it->second.raw.y)>std::hypot(raw.x,raw.y)) raw=it->second.raw;
   ++it;
 }}
 const auto target=pdz::input::Curve(raw,rex::cvar::Query<double>("pdz_stick_inner"),rex::cvar::Query<double>("pdz_stick_outer"),pdz::input::StickExponent(rex::cvar::Query<std::string>("pdz_stick_curve")));
 const auto curve=response.Update(target,dt,rex::cvar::Query<double>("pdz_stick_smoothing"),rex::cvar::Query<double>("pdz_stick_acceleration"));
 const double scale=dt*(aiming?rex::cvar::Query<double>("pdz_stick_ads"):1.);
 return {curve.x*rex::cvar::Query<double>("pdz_stick_yaw")*scale,
         -curve.y*rex::cvar::Query<double>("pdz_stick_pitch")*scale*(rex::cvar::Query<bool>("pdz_stick_invert_y")?-1.:1.)};
}
double PDZ_ControllerTurnSeconds(){return last_controller_seconds;}
void PDZ_ShutdownInput() {
 if(auto* rt=rex::Runtime::instance())
   if(auto* system=dynamic_cast<rex::input::InputSystem*>(rt->input_system()))
     system->SetDeviceFilter({});
 rex::input::mnk::SetMenuNavigationCallback({});
 std::lock_guard lock(pad_mutex);
 pads.clear();motion_pads.clear();overlay_pads.clear();
 overlay_capture.store(false);overlay_toggles.store(0);listening=-1;
}
