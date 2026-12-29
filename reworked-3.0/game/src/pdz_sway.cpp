#include "pdz_sway.h"

#include "pdz_guest_access.h"
#include "pdz_aim_retention.h"
#include "pdz_ui_mouse.h"
#include <chrono>
#include <rex/cvar.h>


#include "pdz_cover_follow.h"
#include "pdz_impact.h"
#include "game_cvars.h"
REXCVAR_DEFINE_BOOL(pdz_cover_follow,false,"View","Limited camera follow in cover");

REXCVAR_DEFINE_BOOL(pdz_weapon_sway, false, "View", "Visual weapon sway");
REXCVAR_DEFINE_DOUBLE(pdz_weapon_sway_strength, 1., "View", "Visual weapon sway strength")
    .range(0., 2.);
REXCVAR_DEFINE_BOOL(pdz_free_aim, false, "Input", "Independent first-person hip-fire aim");
REXCVAR_DEFINE_DOUBLE(pdz_free_aim_width, .32, "Input", "Free aim area as a fraction of the viewport")
    .range(.12, .50);

REXCVAR_DEFINE_BOOL(pdz_ads_sway,false,"View","Allow Classic sway through zoom");
REXCVAR_DEFINE_BOOL(pdz_ads_free_aim,false,"Input","Free aim while zoomed");
REXCVAR_DEFINE_DOUBLE(pdz_sway_deadzone,.017453,"View","Sway threshold in radians").range(0.,.06);
REXCVAR_DEFINE_DOUBLE(pdz_sway_smoothing,.065,"View","Sway response in seconds").range(0.,.2);
REXCVAR_DEFINE_BOOL(pdz_native_aim_assist,true,"Aiming","Use game profile when Classic assist is off");
REXCVAR_DEFINE_DOUBLE(pdz_assist_area,1.,"Aiming","Target acquisition area scale").range(.75,1.5);
REXCVAR_DEFINE_DOUBLE(pdz_close_gain,1.,"Aiming","Close-range attraction").range(1.,2.);
namespace pdz::sway {
std::atomic<uint32_t> settings_generation{0};

namespace {
std::atomic<double> pose_strength{1.};
std::atomic<double> aim_width{.32};

struct State {
  uint8_t* base = nullptr;
  uint32_t player = 0;
  uint32_t weapon = 0;
  uint32_t settings = 0;
  input::Point point;
  input::Point pose;
  input::Point response;
  double extent = 0.;
  bool ads=false;
  bool mouse=false;
};
thread_local State state;

void UpdateSettings() {
  pose_strength.store(REXCVAR_GET(pdz_weapon_sway_strength), std::memory_order_relaxed);
  aim_width.store(REXCVAR_GET(pdz_free_aim_width), std::memory_order_relaxed);
  const uint32_t flags = (REXCVAR_GET(pdz_weapon_sway) ? kWeaponPose : 0) |
                         (REXCVAR_GET(pdz_ads_free_aim) ? kAdsFree : 0u) |
                         (REXCVAR_GET(pdz_ads_sway) ? kAdsPose : 0u) |
                         (REXCVAR_GET(pdz_free_aim) ? kFreeAim : 0);
  const uint32_t generation = ((settings_generation.load(std::memory_order_relaxed) & ~15u) + 16u);
  settings_generation.store(generation | flags, std::memory_order_relaxed);
}

uint32_t HeldWeapon(const Guest& guest, uint32_t player) {
  // The two weapon slots are part of the already validated player object.
  const auto left = guest.Word(player + 4076);
  const auto right = guest.Word(player + 4080);
  return left && right && left != right ? 0 : (right ? right : left);
}

bool CanUse(uint32_t feature, uint8_t* base, uint32_t player) {
  const auto settings = settings_generation.load(std::memory_order_relaxed);
  if (!(settings & feature) || settings != state.settings || !state.weapon ||
      player != state.player || base != state.base) {
    return false;
  }
  // Consumers already operate on this native player object. Confirm that the
  // accepted conditioned input still belongs to its current weapon/mode.
  const Guest guest{base};
  return guest.Word(player) == 0x820C93A0 && !base[player + 0x16A3] && !base[player + 0x16B9] &&
         (guest.Float(player + 6416)>.001f)==state.ads && HeldWeapon(guest, player) == state.weapon;
}

input::Point ViewTangents(const Guest& guest, uint32_t player) {
  const auto body = guest.ReadPointer(player + 6560, 1152);
  const auto camera = body.Follow(1148, 104);
  const auto display = guest.ReadPointer(0x82D6B2BC, 112);
  if (!camera || !display) return {};
  const double fov = guest.Float(camera.Address() + 68);
  const double width = guest.Float(camera.Address() + 96);
  const double height = guest.Float(camera.Address() + 100);
  const double display_width = guest.Float(display.Address() + 104);
  const double display_height = guest.Float(display.Address() + 108);
  const double projection_scale = guest.Float(camera.Address() + 72);
  if (!(fov > 0. && fov < 3.1 && width > 0. && height > 0. &&
        display_width > 0. && display_height > 0. && projection_scale > 0.)) {
    return {};
  }
  const double vertical = std::tan(fov * .5);
  const double horizontal = vertical * width * display_height * projection_scale / (height * display_width);
  if (!std::isfinite(horizontal) || horizontal <= 0.) return {};
  return {horizontal, vertical};
}
}

void Initialize() {
  auto follow=[] {pdz::cover::enabled.store(REXCVAR_GET(pdz_cover_follow),std::memory_order_relaxed);};
  rex::cvar::RegisterChangeCallback("pdz_cover_follow",[follow](std::string_view,std::string_view){follow();});
  follow();
  for (auto name : {"pdz_weapon_sway", "pdz_weapon_sway_strength", "pdz_free_aim",
                    "pdz_free_aim_width","pdz_ads_sway","pdz_ads_free_aim","pdz_sway_deadzone","pdz_sway_smoothing"}) {
    rex::cvar::RegisterChangeCallback(name, [](std::string_view, std::string_view) {
      UpdateSettings();
    });
  }
  UpdateSettings();
}

void Reset() {
  if (state.player) state = {};
}

input::Point Advance(uint32_t settings, uint8_t* base, uint32_t player,
                     bool eligible, input::Point turn, double seconds, bool direct_input) {
  if (!(settings & kMotion) || !eligible || !(seconds > 0. && seconds <= .1) ||
      !std::isfinite(turn.x) || !std::isfinite(turn.y)) {
    Reset();
    return turn;
  }

  // Advance once after the normal mouse/stick/gyro merge. The cursor stores
  // through the original HUD object and uses the game's native render cadence.
  Guest::ReadCache reads;
  const Guest guest{base, &reads};
  const uint32_t weapon = HeldWeapon(guest, player);
  const float zoom=guest.Float(player+6416);
  const bool ads=zoom>.001f;
  const bool freeAim=(settings&(ads?kAdsFree:kFreeAim))!=0;
  const bool pose=(settings&kWeaponPose)&&(!ads||(settings&kAdsPose));
  if ((!freeAim&&!pose)||!weapon || !guest.Access(weapon, 96) || guest.Word(weapon + 92) != player ||
      !std::isfinite(zoom)) {
    Reset();
    return turn;
  }
  if (state.base != base || state.player != player || state.weapon != weapon ||
      state.settings != settings || state.ads!=ads) {
    state = {base, player, weapon, settings};
    state.ads=ads;
  }

  // Native mouse and controller are conditioned separately in 2.9. Only
  // the latest moving device advances the spring during idle stick polls.
  if(state.mouse&&!turn.x&&!turn.y)return turn;
  state.mouse=false;
  const auto tangent = ViewTangents(guest, player);
  const double extent = 1. - guest.Float(player + 6812);
  input::Point follow;
  if (!direct_input) {
    state.point = {};
    state.extent = 0.;
  } else if (freeAim) {

    if (tangent.x > 0. && tangent.y > 0. && extent > 0. && extent <= 1.) {
      const double width = aim_width.load(std::memory_order_relaxed);
      // Game projection uses up-positive Y. The input bridge uses down-positive Y.
      const auto aim_motion = turn;
      turn.x = SplitAxis(aim_motion.x, tangent.x, width, state.point.x);
      turn.y = -SplitAxis(-aim_motion.y, tangent.y, .75 * width, state.point.y);
      follow = {-std::atan(state.point.x * tangent.x), -std::atan(state.point.y * tangent.y)};
      state.extent = extent;
    } else {
      state.point = {};
      state.extent = 0.;
    }
  }

  if (pose && (!freeAim || !direct_input)) {
    // Published Classic profile. The camera gets the whole turn immediately.
    // Filter angular velocity once, then share the deadzoned offset with
    // the weapon, native reticle and firing ray.
    constexpr double rad = 3.14159265358979323846 / 180.;
    const double amount = 4. * pose_strength.load(std::memory_order_relaxed);
    const double limit = .06 * amount;
    const double response=REXCVAR_GET(pdz_sway_smoothing);
    const double blend=response>0.?-std::expm1(-seconds/response):1.;
    const double threshold=REXCVAR_GET(pdz_sway_deadzone);
    // Keep the apparent displacement bounded when the lens narrows.
    const double lens=ads?std::clamp(extent,.001,1.):1.;
    if (std::abs(turn.x * rad) > .5 || std::abs(turn.y * rad) > .5)
      state.response = {};
    const auto axis = [&](double delta, double gain, double& filtered) {
      const double target = std::clamp(delta * rad / seconds * gain * amount, -limit*lens, limit*lens);
      filtered = std::lerp(filtered, target, blend);
      return std::copysign(std::max(0., std::abs(filtered) - threshold*lens), filtered);
    };
    if (std::abs(turn.x * rad) <= .5 && std::abs(turn.y * rad) <= .5)
      state.pose = {axis(-turn.x, .035, state.response.x), axis(turn.y, .025, state.response.y)};
    else state.pose = {};
  } else if (pose) {
    const double strength = pose_strength.load(std::memory_order_relaxed);
    // A spring-like response to camera motion plus the actual free aim
    // direction. Rotation stays local to the viewmodel's matrix inputs.
    const double weight = -std::expm1(-seconds / .055);
    const double lag_x = std::clamp(-turn.x / seconds * .00065, -.065, .065);
    const double lag_y = std::clamp(turn.y / seconds * .00065, -.065, .065);
    state.pose.x = std::lerp(state.pose.x, std::clamp(follow.x + strength * lag_x, -.35, .35), weight);
    state.pose.y = std::lerp(state.pose.y, std::clamp(follow.y + strength * lag_y, -.3, .3), weight);
  }
  // In ordinary turning, derive aim from the damped weapon pose. Camera
  // motion still follows the regular input path.
  if (!freeAim || !direct_input) {
    state.point = {};
    state.extent = 0.;
    if (pose && tangent.x > 0. && tangent.y > 0. &&
        extent > 0. && extent <= 1.) {
      state.point = {std::clamp(-std::tan(state.pose.x)/tangent.x,-.45,.45),
                     std::clamp(-std::tan(state.pose.y)/tangent.y,-.4,.4)};
      state.extent = extent;
    }
  }
  return turn;
}

input::Point MouseTurn(uint8_t* base,uint32_t player,input::Point turn,double seconds){
  if(!turn.x&&!turn.y&&!state.mouse)return turn;
  state.mouse=false;
  const auto settings=settings_generation.load(std::memory_order_relaxed);
  const auto result=Advance(settings,base,player,true,turn,seconds);
  state.mouse=state.player==player;
  return result;
}

void AdjustRay(uint8_t* base, uint32_t player, uint32_t native_point, double& x, double& y) {
  // This caller passes its completed point. The original projection divides
  // by the weapon extent after adding spread, so convert our normalized point.
  if (native_point != player + 8024 || assist::OwnsPoint(player) || !CanUse(kMotion, base, player) ||
      state.extent == 0. || !std::isfinite(x) || !std::isfinite(y)) return;
  x += state.point.x * state.extent;
  y += state.point.y * state.extent;
}

void AdjustCursor(uint8_t* base, uint32_t player, uint32_t weapon, double& x, double& y) {
  if (assist::OwnsPoint(player)) {
    const Guest guest{base};
    const double extent=1.-guest.Float(player+6812);
    const double target_x=guest.Float(player+8024), target_y=guest.Float(player+8028);
    if (extent>0. && extent<=1. && std::isfinite(target_x) && std::isfinite(target_y)) {
      x=std::clamp(target_x/extent,-1.,1.);
      y=-std::clamp(target_y/extent,-1.,1.);
      return;
    }
  }
  if (weapon != state.weapon || !CanUse(kMotion, base, player) ||
      state.extent == 0. || !std::isfinite(x) || !std::isfinite(y)) return;
  x += state.point.x;
  y -= state.point.y; // The native cursor copy has inverted Y already.
}

void AdjustFireAxis(uint8_t* base, uint32_t player, double& value, bool vertical) {
  if (assist::OwnsPoint(player) || !CanUse(kMotion, base, player) || state.extent == 0. || !std::isfinite(value)) return;
  value += vertical ? state.point.y : state.point.x;
}

void AdjustViewmodel(uint8_t* base, uint32_t player, double& vertical, double& horizontal) {
  if (!CanUse(kWeaponPose, base, player) || !std::isfinite(vertical) || !std::isfinite(horizontal)) return;
  if (assist::OwnsPoint(player)) {
    const Guest guest{base};
    const auto tangent=ViewTangents(guest,player);
    const double extent=1.-guest.Float(player+6812);
    const double x=guest.Float(player+8024), y=guest.Float(player+8028);
    if(extent>0. && extent<=1. && tangent.x>0. && tangent.y>0. && std::isfinite(x) && std::isfinite(y)){
      horizontal-=std::atan(std::clamp(x/extent,-1.,1.)*tangent.x);
      vertical-=std::atan(std::clamp(y/extent,-1.,1.)*tangent.y);
      return;
    }
  }
  horizontal += state.pose.x;
  vertical += state.pose.y;
}
}

REXCVAR_DEFINE_BOOL(pdz_classic_aim_assist, false, "Aiming", "Classic target pickup and retention");

namespace pdz::assist {
std::atomic<bool> enabled{false};
namespace {
struct Selection {
  uint32_t player=0, assist=0, weapon=0;
  int64_t now=0;
  aim::Retention retention;
  aim::Swivel swivel;
  bool active=false,applied=false;
};
thread_local Selection selection;
}
void Initialize() {
  const auto publish=[] { enabled.store(REXCVAR_GET(pdz_classic_aim_assist),std::memory_order_relaxed); };
  rex::cvar::RegisterChangeCallback("pdz_classic_aim_assist",
    [publish](std::string_view,std::string_view) { publish(); });
  publish();
}
void Begin(uint8_t* base,uint32_t assist) {
  const Guest guest{base};
  selection.active=false;
  if(!guest.Access(assist,120) || UiMouseCaptured()) { selection={}; return; }
  const auto player=guest.Word(assist+12);
  const auto root=guest.Pointer(0x82E35468,0x3BC);
  const auto camera=guest.Pointer(0x82D68320,0x540);
  const auto mode=camera?guest.Pointer(camera+0x53C,12):0;
  if(!player||!root||guest.Word(root+0x3B8)!=player||!mode||base[mode+11]!=0||
      !guest.Access(player,0x2000)||guest.Word(player)!=0x820C93A0||
      base[player+0x16A3]||base[player+0x16B9]||guest.Float(player+6416)!=0) {
    selection={};
    return;
  }
  const auto weapon=guest.Word(player+4080);
  if(selection.player!=player||selection.assist!=assist||selection.weapon!=weapon)
    selection={};
  selection.player=player;
  selection.weapon=weapon;
  selection.assist=assist;
  selection.now=std::chrono::duration_cast<std::chrono::milliseconds>(
    std::chrono::steady_clock::now().time_since_epoch()).count();
  selection.active=true;
}
void Expand(uint8_t* base,uint32_t assist,uint32_t target,uint32_t rectangle,double x,double y) {
  if(!selection.active||selection.assist!=assist||!target)return;
  const Guest guest{base};
  if(!guest.Access(rectangle,16,true))return;
  aim::RetentionRect rect{guest.Float(rectangle),guest.Float(rectangle+4),
    guest.Float(rectangle+8),guest.Float(rectangle+12)};
  if(!selection.retention.Expand(target,selection.now,x,y,0.,0.,rect)){
    const double scale=REXCVAR_GET(pdz_assist_area);
    if(scale==1.||!(rect.width>0&&rect.height>0)||!std::isfinite(rect.width+rect.height))return;
    rect.x+=rect.width*(1.-scale)*.5;rect.y+=rect.height*(1.-scale)*.5;
    rect.width*=scale;rect.height*=scale;
  }
  guest.StoreFloat(rectangle,float(rect.x));
  guest.StoreFloat(rectangle+4,float(rect.y));
  guest.StoreFloat(rectangle+8,float(rect.width));
  guest.StoreFloat(rectangle+12,float(rect.height));
}
void End(uint8_t* base,uint32_t assist,bool applied) {
  if(!selection.active||selection.assist!=assist)return;
  const auto target=Guest{base}.Word(assist+20);
  selection.retention.Observe(target,applied,selection.now);
  selection.applied=applied&&target;
  // sub_824E2028 returns these two correction components to the native
  // aim solver. Ease once here so the weapon and both cursors agree.
  const Guest guest{base};
  auto& swivel=selection.swivel;
  if(!selection.applied || !guest.Access(assist+56,8,true)) swivel={};
  else if(swivel.Step(target,selection.now,guest.Float(assist+56),guest.Float(assist+60))) {
    guest.StoreFloat(assist+56,float(swivel.x));
    guest.StoreFloat(assist+60,float(swivel.y));
  }
  selection.active=false;
}
bool Active(uint32_t assist) { return selection.active&&selection.assist==assist; }
bool OwnsPoint(uint32_t player) {
  return player&&selection.player==player&&selection.applied&&
         enabled.load(std::memory_order_relaxed)&&
         std::chrono::duration_cast<std::chrono::milliseconds>(
           std::chrono::steady_clock::now().time_since_epoch()).count()-selection.now<=100;
}
}

namespace pdz::assist {
bool Block(uint8_t* base,uint32_t player){
  if(!player)return false;
  // Both callers already use this player for native camera and shot data.
  // Leave the other human views, bots and cinematics to the game.
  Guest g{base};
  const auto root=g.Pointer(0x82e35468,0x3bc);
  if(!root||g.Word(root+0x3b8)!=player)return false;
  const bool blocked=g.Float(player+6416)>.001f||g.Float(player+6812)>.001f||
      (!enabled.load(std::memory_order_relaxed)&&!REXCVAR_GET(pdz_native_aim_assist));
  if(blocked&&selection.player==player)selection={};
  return blocked;
}
double Strength(uint8_t* base,uint32_t a){
  const auto gain=REXCVAR_GET(pdz_close_gain);
  if(gain<=1.)return 1.;
  const Guest g{base};
  if(!g.Word(a+20))return 1.;
  const double d=std::hypot(g.Float(a+36)-g.Float(a+64),g.Float(a+40)-g.Float(a+68),g.Float(a+44)-g.Float(a+72));
  if(!std::isfinite(d))return 1.;
  const double t=std::clamp((d-500.)/1500.,0.,1.);
  return 1.+(gain-1.)*(1.-t*t*(3.-2.*t));
}
}
namespace pdz::cover {
using Clock=impact::Clock;
using Vec=impact::Vec;
using Matrix=std::array<float,16>;
struct Anchor {
  uint32_t player{},camera{},attachment{},weapon{},lens{};
  Clock::time_point time{};
  Vec eye{},body{};
  Matrix display{},aim{};
  float fov{},aspect{};
  bool adjusted=false;
};
// Only the same local game thread may compose, acquire and submit this point.
thread_local Anchor a;
thread_local uint32_t owner;
// Require the native ray and camera callbacks to share the same local update
// thread before reducing translation. No render/game cross-thread snapshots.
thread_local uint32_t rayPlayer;
thread_local Clock::time_point raySeen;
thread_local Clock::time_point composed;
thread_local uint32_t acquisition;
thread_local float dx,dy;
void Branch(uint32_t p,uint32_t branch){
  owner=(branch&255)?0:p;
  composed=Clock::now();
  if(!owner){a={};rayPlayer=0;}
}
bool Local(const Guest& g,uint32_t p,uint32_t cam){
  if(!p||!cam||!g.Access(p,0x2000)||g.Word(p)!=0x820C93A0u||
     g.base[p+0x16B9]!=1||g.base[p+0x16A3]||REXCVAR_GET(pdz_tp_enable))return false;
  auto root=g.Pointer(0x82E35468u,0x3BC);
  if(!root || g.Word(root+0x3B8)!=p || g.Pointer(0x82D68320,0x540)!=cam)return false;
  auto mode=g.Pointer(cam+0x53c,12);
  return mode && g.base[mode+11]==3;
}
void Compose(uint8_t* base,uint32_t cam,uint32_t matrix){
  auto now=Clock::now();
  const auto p=owner;
  acquisition=0;dx=dy=0;
  auto prev=a;a={};
  if(!p || now-composed>std::chrono::milliseconds(100) || matrix!=cam+1024)return;
  Guest::ReadCache cache; Guest g{base,&cache};
  if(!Local(g,p,cam)){rayPlayer=0;return;}
  auto body=g.Pointer(p+228,388),lens=g.Pointer(cam+60,104),display=g.Pointer(0x82D6B2BC,112);
  auto attachment=g.Pointer(p+7344),weapon=g.Pointer(p+4080);
  if(!weapon)weapon=g.Pointer(p+4076);
  if(!body||!attachment||!weapon||!lens||!display||g.Word(body)!=0x820CC6B0u)return;
  Matrix m{};
  for(int i=0;i<16;i++){m[i]=g.Float(matrix+4*i);if(!std::isfinite(m[i]))return;}
  Vec pos{},eye{};
  for(int i=0;i<3;i++){
    pos[i]=g.Float(body+376+4*i);
    if(!std::isfinite(pos[i]))return;
    for(int j=0;j<3;j++){
      float dot=0;
      for(int k=0;k<3;k++)dot+=m[4*i+k]*m[4*j+k];
      if(!(std::abs(dot-(i==j))<.005f))return;
      eye[i]-=m[4*i+j]*m[12+j];
    }
    if(!std::isfinite(eye[i]))return;
  }
  float aspect=(g.Float(lens+96)/g.Float(lens+100))*(g.Float(display+108)/g.Float(display+104))*g.Float(lens+72);
  float fov=g.Float(lens+68);
  if(!(aspect>.1f&&aspect<10&&fov>.01f&&fov<3.14f))return;
  a={p,cam,attachment,weapon,lens,now,eye,pos,m,m,fov,aspect};
  if(rayPlayer!=p || now-raySeen>std::chrono::milliseconds(100) || prev.player!=p||prev.camera!=cam||prev.attachment!=attachment||prev.weapon!=weapon||prev.lens!=lens||
     now-prev.time>std::chrono::milliseconds(100)||
     std::hypot(pos[0]-prev.body[0],pos[2]-prev.body[2])>100||
     std::hypot(eye[0]-prev.eye[0],eye[2]-prev.eye[2])>100)return;
  // Preserve native rotation and height. Only 35% of the horizontal eye displacement is visible.
  a.body=prev.body;
  a.eye={prev.eye[0],eye[1],prev.eye[2]};
  if(!g.Access(matrix+48,12,true)){a={};return;}
  for(int j=0;j<3;j++){
    float offset=(eye[0]-a.eye[0])*m[j]+(eye[2]-a.eye[2])*m[8+j];
    a.aim[12+j]+=offset;
    a.display[12+j]+=.65f*offset;
    g.StoreFloat(matrix+48+4*j,a.display[12+j]);
  }
  a.adjusted=true;
}
void Ray(uint8_t* base,uint32_t p,uint32_t origin,uint32_t end,double& x,double& y,double& z){
  acquisition=0;
  if(p==a.player && p){rayPlayer=p;raySeen=Clock::now();}
  if(!a.adjusted || a.player!=p || Clock::now()-a.time>std::chrono::milliseconds(100))return;
  Guest::ReadCache cache;Guest g{base,&cache};
  if(!Local(g,p,a.camera)||!g.Access(origin,28,true)||!g.Access(end,12,true))return;
  // Offset both ends of the targeting ray equally. Leave direction, spread and the physical muzzle alone.
  Vec nearPoint{},farPoint{};
  for(unsigned i=0;i<3;i++){
    float d=a.eye[i]-g.Float(origin+4*i);
    nearPoint[i]=g.Float(origin+16+4*i)+d;
    farPoint[i]=g.Float(end+4*i)+d;
    if(!(std::abs(d)<150) || !std::isfinite(nearPoint[i])||!std::isfinite(farPoint[i]))return;
  }
  for(unsigned i=0;i<3;i++){
    g.StoreFloat(origin+16+4*i,nearPoint[i]);
    g.StoreFloat(end+4*i,farPoint[i]);
  }
  x=nearPoint[0];y=nearPoint[1];z=nearPoint[2];
  acquisition=end;
}
void Resolve(uint8_t* base,uint32_t p,uint32_t end){
  if(!acquisition||acquisition!=end||p!=a.player)return;
  acquisition=0;
  Guest g{base};if(!g.Access(end,12))return;
  Vec target{g.Float(end),g.Float(end+4),g.Float(end+8)};
  float u,v,s,t;
  dx=dy=0;
  if(impact::Project(target,a.aim,a.fov,a.aspect,u,v)&&impact::Project(target,a.display,a.fov,a.aspect,s,t)){
    dx=s-u;dy=v-t;
  }
}
void Cursor(uint32_t p,uint32_t weapon,double& x,double& y){
  if(a.adjusted&&a.player==p&&a.weapon==weapon&&Clock::now()-a.time<std::chrono::milliseconds(100)
      &&std::abs(x+dx)<=1&&std::abs(y+dy)<=1){x+=dx;y+=dy;}
}
}
