// Use the title's HUD render thread and the state bracket it already opens.
#include "pdz_gameplay_hud.h"
#include "pdz_impact.h"
#include "pdz_classic_hud_geometry.h"
#include "pdz_guest_access.h"
#include "pdz_native_scope.h"
#include <chrono>
#include "utils.h"
#include <fstream>
#include <string_view>
#include <cstdio>

#include <rex/cvar.h>
#include <rex/hook.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <optional>

REXCVAR_DEFINE_BOOL(pdz_wall_marker,true,"HUD","Indicate obstructed third-person hip fire");
REXCVAR_DEFINE_BOOL(pdz_custom_hud, false, "HUD", "Draw compact local health, shield and ammo status");
REXCVAR_DEFINE_BOOL(pdz_custom_reticle, false, "HUD", "Replace the local hip-fire reticle");
REXCVAR_DEFINE_BOOL(pdz_custom_ads_reticle,false,"HUD","Replace verified ADS reticle sprites");
REXCVAR_DEFINE_BOOL(pdz_ads_reticle_dot,false,"HUD","Use a dot for the custom ADS reticle");
REXCVAR_DEFINE_DOUBLE(pdz_ads_reticle_scale,1.,"HUD","Custom ADS reticle scale").range(.5,3.);
REXCVAR_DEFINE_BOOL(pdz_custom_scope, false, "HUD", "Add custom scoped sight markings");

REXCVAR_DEFINE_STRING(pdz_crosshair_style, "cross", "Gameplay/Crosshair",
                      "Crosshair style")
    .allowed({"dot", "outlined_dot", "circle", "cross", "cross_dot", "chevron"});
REXCVAR_DEFINE_DOUBLE(pdz_crosshair_size, 6.0, "Gameplay/Crosshair",
                      "Dot radius or cross arm length")
    .range(0.0, 32.0);
REXCVAR_DEFINE_DOUBLE(pdz_crosshair_gap, 0.0, "Gameplay/Crosshair",
                      "Gap between center and cross arms")
    .range(0.0, 32.0);
REXCVAR_DEFINE_DOUBLE(pdz_crosshair_thickness, 3.0, "Gameplay/Crosshair",
                      "Crosshair line thickness")
    .range(1.0, 8.0);
REXCVAR_DEFINE_DOUBLE(pdz_crosshair_outline, 0.0, "Gameplay/Crosshair",
                      "Black outline thickness")
    .range(0.0, 4.0);
REXCVAR_DEFINE_INT32(pdz_crosshair_opacity, 135, "Gameplay/Crosshair",
                     "Crosshair opacity from 0 to 255")
    .range(0, 255);
REXCVAR_DEFINE_INT32(pdz_crosshair_red, 0, "Gameplay/Crosshair", "Crosshair red channel")
    .range(0, 255);
REXCVAR_DEFINE_INT32(pdz_crosshair_green, 255, "Gameplay/Crosshair", "Crosshair green channel")
    .range(0, 255);
REXCVAR_DEFINE_INT32(pdz_crosshair_blue, 0, "Gameplay/Crosshair", "Crosshair blue channel")
    .range(0, 255);


REXCVAR_DEFINE_BOOL(pdz_hide_stock_hud,false,"HUD","Hide stock gameplay widgets");
REXCVAR_DEFINE_BOOL(pdz_hide_stock_meters,false,"HUD","Hide original health and ammo");
REXCVAR_DEFINE_BOOL(pdz_hide_original_crosshair,false,"HUD","Hide the original hip-fire sight");
REXCVAR_DEFINE_BOOL(pdz_hide_interaction_prompts,false,"HUD","Hide action prompts");
REXCVAR_DEFINE_BOOL(pdz_auto_hide_updates,true,"HUD","Fade objective update icon after four seconds");
REXCVAR_DEFINE_BOOL(pdz_classic_hud_hide_objective,false,"HUD","Hide objective display");
REXCVAR_DEFINE_BOOL(pdz_health_auto_hide,false,"HUD","Show health on damage");
REXCVAR_DEFINE_DOUBLE(pdz_health_hide_delay,4.,"HUD","Health timeout").range(1.,30.);
REXCVAR_DEFINE_BOOL(pdz_ammo_auto_hide,false,"HUD","Hide inactive ammo");
REXCVAR_DEFINE_DOUBLE(pdz_ammo_hide_delay,5.,"HUD","Ammo timeout").range(1.,30.);
REXCVAR_DEFINE_DOUBLE(pdz_ammo_hud_scale,1.,"HUD","Ammo size").range(.25,2.);
REX_EXTERN(sub_8273B798);
REX_EXTERN(sub_8273B828);
REX_EXTERN(sub_8225EAE8);
REX_EXTERN(sub_8225EC98);
REX_EXTERN(sub_826D46F8);
REX_EXTERN(sub_826D9D10);

namespace pdz::hud {
std::atomic<uint32_t> features{0};
static_assert(std::atomic<uint32_t>::is_always_lock_free);

namespace {
constexpr uint32_t device_slot = 0x82E2A7B0;
constexpr uint32_t vertex_row = 0x82D1E508;
constexpr uint32_t pixel_row = 0x82D1E588;
constexpr uint32_t dark = 0xB0121B26;
constexpr uint32_t ice = 0xEFCEF8FA;
constexpr uint32_t aqua = 0xE04CD6CF;
constexpr uint32_t amber = 0xEAFBD18B;
constexpr uint32_t faint = 0x505C8798;
thread_local uint32_t replaced_object = 0;

using Clock=std::chrono::steady_clock;
constexpr uint32_t DrawAdsArt = 1u << 10;
struct ScopeState {
  uint32_t weapon=0;
  bool large=false;
  float zoom=1;
  Clock::time_point seen{}, drawn{},entered{};
};
thread_local ScopeState scopeState;

enum Widget : uint32_t { Large=1024, Small=2048, Generic=4096 };
struct WidgetCache {
  uint32_t handle=0, element=0, name=0, parent=0, mask=0;
  Message message=Message::None;
};
thread_local std::array<WidgetCache,2048> widgets{};

// Called only on cache misses. XUI identifiers are big-endian UTF-16.
using IdBuffer=std::array<char,96>;
std::string_view Name(const Guest& g,uint32_t addr,IdBuffer& buf) {
  if(!g.Access(addr,buf.size()*2))return {};
  for(unsigned i=0;i<buf.size();++i){
    const auto c=rex::memory::load_and_swap<uint16_t>(g.base+addr+i*2);
    if(!c)return {buf.data(),i};
    if(c>127)return {};
    buf[i]=char(c);
  }
  return {};
}
uint32_t ScopeMask(std::string_view resource) {
  const auto name=classic::ScopeResourceName(resource);
  const bool generic=classic::VerifiedGenericScopeResource(name,2);
  if(!generic&&!classic::ConventionalScopeResource(name))return 0;
  return (name.starts_with("aid_darkxui_ingame_large_")?Large:Small)|(generic?Generic:0u);
}
std::string_view OwnerScene(const Guest& g,uint32_t handle,IdBuffer& buf) {
  // An inherited element may only carry the scene URI on its logical owner.
  if(!g.Access(0x82D35760,12))return {};
  const auto table=g.Word(0x82D35760),count=g.Word(0x82D35768);
  if(!count||count>16384||!g.Access(table,12*count))return {};
  const auto component=[&](uint32_t h)->uint32_t {
    const auto index=h&65535u;
    if(index>=count)return {};
    const auto row=table+12*index;
    if(rex::memory::load_and_swap<uint16_t>(g.base+row)!=(h>>16)||!(g.base[row+3]&1))return {};
    return g.Pointer(row+4,32);
  };
  auto part=component(handle);
  if(!part||g.Word(part)!=handle)return {};
  auto owner=g.Pointer(part+12,32);
  if(!owner||component(g.Word(owner))!=owner||g.Word(owner+12)!=owner)return {};
  for(unsigned i=0;i<16&&owner;++i){
    if(g.Word(owner+24)==0x8276C6F0u){
      const auto data=g.Pointer(owner+28,28);
      if(data)return Name(g,g.Word(data+24),buf);
      return {};
    }
    owner=g.Pointer(owner+4,32);
  }
  return {};
}
uint32_t Classify(const Guest& g,uint32_t handle,uint32_t name,uint32_t parent,Message& message) {
  IdBuffer buf{};
  const auto id=Name(g,name,buf);
  if(auto scope=ScopeMask(id)){
    if(!(scope&Generic))return scope;
    IdBuffer scene{};
    return ScopeMask(classic::ResolveSight(id,OwnerScene(g,handle,scene)));
  }
  if(id=="textSubtitle"||id=="labelCutsceneSubtitle")return 0;
  const bool meters=id=="barHealth"||id=="barMaxHealth"||id=="barArmour"||
      id=="AmmoBarL"||id=="AmmoBarR"||id=="AmmoMetersL"||id=="AmmoMetersR";
  const bool objective=id=="textObjectiveTitle"||id=="textObjectiveInfo"||
      id=="textObjectiveMessages"||id=="imageObjectiveMessages"||
      id=="HUD_objectiveinfo"||id=="HUD_objectivetitle";
  const bool pickup=id=="PickUpDropScene";
  const bool action=pickup||id=="textAction"||id=="textContext"||id=="textGadgetContext";
  const uint32_t mask=meters?HideMeters:objective?HideObjectives:action?HidePrompts:0u;
  // The game can mount the same meter groups below other scene roots.
  // Match the published meter IDs on attached elements only. No scene walk
  // or per-frame name lookup is needed on cache hits.
  if(meters && g.Access(parent,44)) return HideMeters | HideAll;
  IdBuffer ownerName{};
  for(unsigned depth=0;depth<16&&g.Access(parent,44);++depth){
    const auto rootId=Name(g,g.Word(parent+4),ownerName);
    if(rootId=="aid_darkxui_ingame_hud_HD_1player" ||
       (mask && (rootId=="PickUpDropScene" || rootId=="aid_darkxui_ingame_hud_SD_1player"))){
      if(pickup)message=Message::Pickup;
      else if(id=="textContext"||id=="textGadgetContext")message=Message::Context;
      else if(action)message=Message::Prompt;
      else if(id=="textObjectiveInfo")message=Message::Detail;
      else if(id=="imageObjectiveMessages")message=Message::UpdateIcon;
      else if(id=="textObjectiveMessages")message=Message::UpdateText;
      else if(id=="textObjectiveTitle")message=Message::Objective;
      return mask | ((mask || (depth == 0 && !id.empty() && id != "XuiSceneBlank")) ? HideAll : 0u);
    }
    if(!mask)break;
    parent=g.Word(parent+40);
  }
  return ScopeMask(OwnerScene(g,handle,buf));
}
} // namespace

bool SkipElement(uint8_t* base,uint32_t handle,uint32_t element,uint32_t flags,Message* message) {
  if(message)*message=Message::None;
  // At this exact call site the guest has just read offsets 0 through 236.
  if(!handle||!element||!(flags&NativeMask))return false;
  Guest g{base};
  if(g.Word(element)!=handle)return false;
  const auto name=g.Word(element+4),parent=g.Word(element+40);
  auto& cache=widgets[handle%widgets.size()];
  if(cache.handle!=handle||cache.element!=element||cache.name!=name||cache.parent!=parent){
    Guest::ReadCache reads;
    cache={handle,element,name,parent};
    cache.mask=Classify(Guest{base,&reads},handle,name,parent,cache.message);
  }
  // Classic keeps the native formatted strings and their animations even
  // with stock chrome hidden. Explicit text suppression still wins.
  if((flags&FadeUpdates) && cache.message==Message::UpdateIcon && !(flags&HideObjectives) && (!(flags&HideAll)||(flags&Status))){
    if(message)*message=cache.message;
    return false;
  }
  if((flags&Status)&&cache.message!=Message::None){
    if(cache.mask&flags&(HideObjectives|HidePrompts))return true;
    if(message)*message=cache.message;
    return false;
  }
  if(cache.mask&flags&(HideAll|HideMeters|HidePrompts|HideObjectives))return true;
  if(!(flags&Scope)||!(cache.mask&(Large|Small)))return false;
  const auto root=g.Pointer(0x82E35468,0x3BC);
  const auto player=root?g.Pointer(root+0x3B8,0x2010):0;
  if(!player||g.Word(player)!=0x820C93A0||base[player+0x16A3]||base[player+0x16B9])return false;
  const auto primary=g.Word(player+4080),other=g.Word(player+4076);
  if(primary&&other&&primary!=other)return false;
  const auto weapon=primary?primary:other;
  if(!g.Access(weapon,1280)||g.Word(weapon+92)!=player)return false;
  if(cache.mask&Generic){
    const auto def=g.Pointer(weapon+860,1148);
    if(!def)return false;
    if(g.Word(def+1144)!=2){
      // BasicScope is also shared by other weapons. Keep gadgets and
      // unknown models on the native path.
      const auto inst=g.Pointer(weapon+72,4);
      const auto res=inst?g.Pointer(inst,4):0;
      const auto text=res?g.Pointer(res,96):0;
      if(!text)return false;
      const auto* str=reinterpret_cast<const char*>(base+text);
      const auto* end=static_cast<const char*>(std::memchr(str,0,96));
      if(!end)return false;
      if(!classic::ClassicFirearmModel({str,size_t(end-str)}))return false;
    }
  }
  const bool large=(cache.mask&Large)!=0;
  const bool ads=g.Float(player+6416)>.001f;
  // The outgoing small artwork can overlap the incoming large artwork.
  // Never let both reset the current sight in the same frame.
  if(large!=ads)return true;
  auto& state=scopeState;
  const auto now=Clock::now();
  if(state.weapon!=weapon||state.large!=large||now-state.seen>std::chrono::milliseconds(120)){
    const float prior=state.weapon==weapon?state.zoom:1.f;
    state={weapon,large,prior,now,{},now};
  }
  state.seen=now;
  // Reserve the first sight draw. Restore stock artwork if the replacement
  // has not submitted within the bounded transition interval.
  if(now-state.entered<std::chrono::milliseconds(80))return true;
  return state.drawn!=Clock::time_point{}&&now-state.drawn<std::chrono::milliseconds(100);
}

namespace {
struct View {
  float left, top, width, height;
  bool operator==(const View&) const = default;
};

struct StatusValues {
  uint16_t health = 0, recovery = 0, shield = 0;
  uint16_t loaded = 0, reserve = 0, capacity = 0;
  bool health_valid = false;
  bool crouched=false;
  uint8_t function=0; // 0 unknown, 1 primary, 2 alternate
  bool operator==(const StatusValues&) const = default;
};

// Elements are encoded once in GPU byte order while building their batch.
struct Vertex {
  uint32_t x, y, z, color;
};
static_assert(sizeof(Vertex) == 16);
constexpr unsigned max_vertices = 1536;
struct Batch {
  std::array<Vertex, max_vertices> vertices;
  unsigned size = 0;
  void Rect(float x, float y, float w, float h, uint32_t color) {
    if (w <= 0 || h <= 0 || size + 6 > vertices.size()) return;
    const auto bits = [](float n) { return std::byteswap(std::bit_cast<uint32_t>(n)); };
    const uint32_t tint = std::byteswap(color);
    const Vertex a{bits(x), bits(y), 0, tint}, b{bits(x + w), bits(y), 0, tint},
        c{bits(x + w), bits(y + h), 0, tint}, d{bits(x), bits(y + h), 0, tint};
    vertices[size++] = a;
    vertices[size++] = b;
    vertices[size++] = c;
    vertices[size++] = a;
    vertices[size++] = c;
    vertices[size++] = d;
  }
};

uint16_t ReadHalf(const Guest& g, uint32_t address) {
  return rex::memory::load_and_swap<uint16_t>(g.base + address);
}

StatusValues ReadStatus(const Guest& g, uint32_t player, uint32_t weapon) {
  StatusValues out;
  if (const auto body = g.Pointer(player + 6560, 984)) {
    const float hp = g.Float(body + 968);
    const float recovery = g.Float(body + 972);
    const float shield = g.Float(body + 976);
    if (std::isfinite(hp) && std::isfinite(recovery) && std::isfinite(shield)) {
      const auto quantize = [](float percent) {
        return uint16_t(std::lround(std::clamp(percent, 0.f, 100.f) * 10.f));
      };
      out.health = quantize(hp);
      out.recovery = std::max(out.health, quantize(recovery));
      out.shield = quantize(shield);
      out.health_valid = true;
    }
  }
  if (!g.Access(weapon, 1320)) return out;
  const auto definition = g.Pointer(weapon + 860, 200);
  if (!definition) return out;
  const auto capacity = ReadHalf(g, definition + 154);
  const auto type = g.base[definition + 199];
  if (!capacity || capacity > 1000 || type >= 16) return out;
  const auto pool = g.Word(weapon + 1100);
  if (pool && !g.Access(pool, 84)) return out;
  // Special abilities can supply a temporary definition. Never guess its mode.
  if(const auto defs=g.Pointer(weapon+1248,8)){
    if(definition==g.Word(defs))out.function=1;
    else if(definition==g.Word(defs+4))out.function=2;
  }
  out.capacity = capacity;
  out.loaded = ReadHalf(g, weapon + 1316);
  out.reserve = pool ? ReadHalf(g, pool + (26 + type) * 2) : ReadHalf(g, weapon + 1318);
  return out;
}

// Optional player-supplied PDNF. Only parse on startup. The independent
// fallback uses a small grid so the HUD doesn't require any external assets.
using Digits=std::array<std::array<unsigned char,5>,10>;
Digits digits{{{7,5,5,5,7},{2,6,2,2,7},{7,1,7,4,7},{7,1,3,1,7},{5,5,7,1,1},
               {7,4,7,1,7},{7,4,7,5,7},{7,1,2,2,2},{7,5,7,5,7},{7,5,7,1,7}}};
bool ReadNumbers(std::istream& f) {
  std::array<unsigned char,198> bytes{};
  if(!f.read(reinterpret_cast<char*>(bytes.data()),bytes.size())||f.peek()!=EOF||
     std::memcmp(bytes.data(),"PDNF0001",8))return false;
  Digits candidate{};
  for(unsigned i=0;i<10;++i){
    const auto* p=bytes.data()+8+i*19;
    if(p[0]!=3||p[1]!=5||p[2]!=4||p[3]!=0)return false;
    for(unsigned j=0;j<15;++j){
      if(p[4+j]!=0&&p[4+j]!=255)return false;
      if(p[4+j])candidate[i][j/3]|=4>>(j%3);
    }
  }
  digits=candidate;
  return true;
}
void AmmoNumber(Batch& batch,uint16_t value,float right,float y,float unit,uint32_t color){
  unsigned count=1;
  for(unsigned n=value;n>=10;n/=10)++count;
  batch.Rect(right-(4*count-.5f)*unit,y-.5f*unit,4*count*unit,6*unit,0xA0000000);
  do {
    right-=3*unit;
    const auto& glyph=digits[value%10];
    // Merge identical adjacent rows and contiguous pixels. No font texture or extra draw.
    for(unsigned row=0,end;row<5;row=end){
      for(end=row+1;end<5&&glyph[end]==glyph[row];++end){}
      for(unsigned col=0;col<3;){
        if(!(glyph[row]&(4>>col))){++col;continue;}
        const unsigned first=col++;
        while(col<3&&(glyph[row]&(4>>col)))++col;
        batch.Rect(right+unit*first,y+unit*row,(col-first)*unit,(end-row)*unit,color);
      }
    }
    right-=unit;
    value/=10;
  }while(value);
}

void DrawNumber(Batch& batch, uint16_t value, float right, float top, float scale,
                uint32_t color) {
  constexpr std::array<uint8_t, 10> digits{
      0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};
  constexpr std::array<std::array<float, 4>, 7> segments{{
      {1, 0, 4, 1}, {5, 1, 1, 4}, {5, 6, 1, 4}, {1, 10, 4, 1},
      {0, 6, 1, 4}, {0, 1, 1, 4}, {1, 5, 4, 1}}};
  do {
    right -= 8.f * scale;
    const auto mask = digits[value % 10];
    value /= 10;
    for (unsigned part = 0; part < segments.size(); ++part) {
      if (!(mask & (1u << part))) continue;
      const auto [x, y, w, h] = segments[part];
      batch.Rect(right + x * scale, top + y * scale, w * scale, h * scale, color);
    }
  } while (value);
}

void AppendClassic(Batch& batch, const classic::Mesh& mesh, float x, float y, float scale) {
  const auto bits=[](float value){return std::byteswap(std::bit_cast<uint32_t>(value));};
  for (const auto& triangle : mesh.triangles) {
    if (batch.size+3>batch.vertices.size()) return;
    for (const auto& vertex : {triangle.a, triangle.b, triangle.c}) {
      const auto [r,g,b,a]=vertex.color;
      const uint32_t color=(uint32_t(a)<<24)|(uint32_t(r)<<16)|(uint32_t(g)<<8)|b;
      batch.vertices[batch.size++]={
          bits(x+vertex.point.x*scale),bits(y+vertex.point.y*scale),0,std::byteswap(color)};
    }
  }
}

void BuildStatus(Batch& batch, const StatusValues& state, const View& view, float scale, float ammoSize) {
  batch.size=0;
  if (state.health_valid) {
    AppendClassic(batch,classic::Health(state.health*.001f,state.shield*.001f,
        state.recovery*.001f),view.left+view.width*.5f-85.f*scale,view.top+45.f*scale,scale);
  }
  if(state.crouched){
    const float u=std::min(view.width/384.f,view.height/216.f);
    const float left=view.left+24*u,top=view.top+view.height-25*u;
    const auto block=[&](int a,int b,int w,int h){
      batch.Rect(left+a*u,top+b*u,w*u,h*u,0xC000FFC0);
    };
    batch.Rect(left-u,top-u,14*u,14*u,0x80000000);
    block(5,0,3,3);block(3,3,4,2);block(7,4,5,1);
    block(2,5,3,2);block(2,7,8,2);block(8,9,2,2);
    block(0,9,4,2);block(8,11,4,1);
  }
  if (state.capacity) {
    const float ammo_scale=ammoSize*std::max(.25f,std::min(view.width/384.f,view.height/216.f));
    const float x=view.left+view.width-33.f*ammo_scale;
    const float bottom=view.top+view.height-13.f*ammo_scale;
    AppendClassic(batch,classic::Ammo(state.loaded,state.capacity),x,bottom-96.f*ammo_scale,ammo_scale);
    AppendClassic(batch,classic::Reserve(state.reserve,
        std::max<uint32_t>(state.reserve,state.capacity*4u)),x,bottom-36.f*ammo_scale,ammo_scale);
    AmmoNumber(batch,state.loaded,x-2.f*ammo_scale,bottom-44.f*ammo_scale,ammo_scale,0xA000FF00);
    AmmoNumber(batch,state.reserve,x-2.f*ammo_scale,bottom-35.f*ammo_scale,ammo_scale,0xA000FFC0);
    if(state.function)
      AppendClassic(batch,classic::FunctionMarker(state.function==2),x-13.f*ammo_scale,bottom-11.f*ammo_scale,ammo_scale);
  }
}

enum Style { Dot, OutlineDot, Circle, Cross, CrossDot, Chevron };
std::atomic<unsigned> style{Cross}, tint{0xffffffff}, revision{0};
std::atomic<float> arm{3},gap{4},thickness{2},outline{1},ammoSize{1},delay{5};
std::atomic<bool> autoHide{false},hideHealth{false};
std::atomic<float> healthDelay{4};
struct DamageDisplay {
  uint32_t owner=0;
  bool valid=false;
  uint16_t hp=0,shield=0;
  Clock::time_point changed{};
  bool Visible(uint32_t player,const StatusValues& v,Clock::time_point now,float seconds) {
    if(!v.health_valid){valid=false;return false;}
    if(!valid||owner!=player||v.health<hp||v.shield<shield)changed=now;
    valid=true;owner=player;hp=v.health;shield=v.shield;
    return now-changed<std::chrono::duration<float>(seconds);
  }
};

void Line(Batch& batch,float x,float y,float u,float v,float width,uint32_t color){
  const float len=std::hypot(u-x,v-y);
  if(len<=0||width<=0||batch.size+6>max_vertices)return;
  const float nx=(y-v)*width/(2*len),ny=(u-x)*width/(2*len);
  const auto point=[&](float a,float b){
    return Vertex{std::byteswap(std::bit_cast<uint32_t>(a)),std::byteswap(std::bit_cast<uint32_t>(b)),0,std::byteswap(color)};
  };
  auto a=point(x+nx,y+ny),b=point(u+nx,v+ny),c=point(u-nx,v-ny),d=point(x-nx,y-ny);
  for(auto q:{a,b,c,a,c,d})batch.vertices[batch.size++]=q;
}

void BuildReticle(Batch& batch,float x,float y,float scale,bool dot){
  const auto color=tint.load(std::memory_order_relaxed);
  const auto shape=dot?OutlineDot:style.load(std::memory_order_relaxed);
  const float length=arm.load()*scale,g=gap.load()*scale,w=thickness.load()*scale;
  const auto layer=[&](float border,uint32_t ink){
    const float h=w*.5f+border;
    if(shape==Circle&&length>0){
      const float r=std::max(length,w);
      // Fixed polygon, no dynamic path or per-frame tessellator.
      static const auto ring=[]{
        std::array<classic::Point,25> points{};
        for(int i=0;i<=24;++i)points[i]={std::cos(i*.261799388f),std::sin(i*.261799388f)};
        return points;
      }();
      for(int i=0;i<24;++i)
        Line(batch,x+r*ring[i].x,y+r*ring[i].y,x+r*ring[i+1].x,y+r*ring[i+1].y,2*h,ink);
    }else if(shape==Chevron&&length>0){
      for(float sign:{-1.f,1.f})Line(batch,x,y,x+sign*length,y+length,2*h,ink);
    }else{
      if(length>0&&(shape==Cross||shape==CrossDot)){
        // Partition the union into non-overlapping strips, including when a
        // small gap is narrower than the stroke. Blend each pixel only once.
        const float outer=g+length+border;
        const float inner=std::max(0.f,g-border);
        const float centre=shape==CrossDot?h:0.f;
        const float cut=std::max(centre,inner);
        if(centre>0)batch.Rect(x-h,y-h,2*h,2*h,ink);
        for(float sign:{-1.f,1.f}){
          const float offset=sign<0?-outer:cut;
          batch.Rect(x+offset,y-h,outer-cut,2*h,ink);
          const float edge=std::max(h,cut);
          batch.Rect(x-h,y+(sign<0?-outer:edge),2*h,outer-edge,ink);
          if(cut<h){
            const float span=std::min(h,outer)-cut;
            const float start=sign<0?-std::min(h,outer):cut;
            batch.Rect(x-cut,y+start,2*cut,span,ink);
            if(outer<h){
              batch.Rect(x-h,y+start,h-outer,span,ink);
              batch.Rect(x+outer,y+start,h-outer,span,ink);
            }
          }
        }
      }else{
        const float radius=(!dot&&(shape==Dot||shape==OutlineDot)&&length>0)?length+border:h;
        batch.Rect(x-radius,y-radius,2*radius,2*radius,ink);
      }
    }
  };
  const float edge=outline.load()*scale;
  if(edge>0&&shape!=Dot)layer(edge,color&0xff000000);
  layer(0,color);
}

// An independent, compact numeric face. Layout uses the original 240-line
// single-player reference. Keep the slash stationary across 9.99 / 10.00.
void ZoomLabel(Batch& batch,const View& view,int current,int selected,uint32_t color){
  const float u=view.height/240.f, mid=view.left+view.width*.5f;
  const float y=view.top+view.height-18.f*u;
  const auto ink=(color&0xffffffu)|((color>>24)*160u/255u<<24);
  // One pen path per glyph, local 5 by 8 coordinates. A space lifts the pen.
  static constexpr const char* paths[]={
    "104051574818070110", "022028 0848", "011040515334070858",
    "01104051534424 445557481807", "4048 30050656",
    "500004445557481807", "50100107184857554404",
    "0050523418", "104051534414030110 1405071848575544",
    "54140301104051574818"};
  auto stroke=[&](float x,float a,float b,float c,float d){
    Line(batch,x+a*u,y+b*u,x+c*u,y+d*u,1.18f*u,ink);
  };
  auto width=[](char c){return c=='.'?3.f:c=='1'?6.f:7.f;};
  auto side=[&](int value,bool right){
    char label[16];
    const int n=std::snprintf(label,sizeof(label),"%d.%02dX",value/100,value%100);
    if(n<=0||n>=int(sizeof(label)))return;
    float w=0;
    for(int i=0;i<n;++i)w+=width(label[i]);
    float x=mid+(right?5.f:-5.f-w)*u;
    batch.Rect(x-u,y-u,(w+1)*u,10.5f*u,((ink>>24)*3/4)<<24);
    for(int i=0;i<n;++i){
      const char c=label[i];
      if(c=='.')batch.Rect(x,y+6.9f*u,1.55f*u,1.55f*u,ink);
      else if(c=='X'){stroke(x,0,1,5,8);stroke(x,5,1,0,8);}
      else if(c>='0'&&c<='9'){
        const char* p=paths[c-'0'];
        bool down=false;
        float a=0,b=0;
        while(*p){
          if(*p==' '){down=false;++p;continue;}
          const float dx=float(p[0]-'0'),dy=float(p[1]-'0');
          if(down)stroke(x,a,b,dx,dy);
          a=dx;b=dy;down=true;p+=2;
        }
      }
      x+=width(c)*u;
    }
  };
  side(current,false);
  batch.Rect(mid-3*u,y-u,6*u,10.5f*u,((ink>>24)*3/4)<<24);
  stroke(mid,-2,8,2,0);
  side(selected,true);
}
void BuildScope(Batch& batch,const View& view,float x,float y,bool large,float current,float selected){
  const auto color=tint.load(std::memory_order_relaxed);
  classic::EmitScope([&](float l,float t,float w,float h,classic::Color){
    batch.Rect(view.left+l,view.top+t,w,h,color);
  },view.width,view.height,large?1.f:1.f/selected,large,{x-view.left,y-view.top});
  const float u=view.height/240.f;
  if(large)batch.Rect(x-u*.5f,y-u*.5f,u,u,color);
  struct Cache {View view{};int a=0,b=0;uint32_t color=0;Batch label;};
  static thread_local Cache cache;
  const int a=int(std::lround(100*current)),b=int(std::lround(100*selected));
  if(cache.view!=view||cache.a!=a||cache.b!=b||cache.color!=color){
    cache.view=view;cache.a=a;cache.b=b;cache.color=color;cache.label.size=0;
    ZoomLabel(cache.label,view,a,b,color);
  }
  if(batch.size+cache.label.size<=max_vertices){
    std::memcpy(batch.vertices.data()+batch.size,cache.label.vertices.data(),cache.label.size*sizeof(Vertex));
    batch.size+=cache.label.size;
  }
}

std::atomic<float> ads_scale{1.f};
void PublishOptions() {
  uint32_t next = impact::active.load(std::memory_order_relaxed) ? Impact : 0u;
  if (rex::cvar::Query<bool>("pdz_custom_hud")) next |= Status | HideMeters;
  if (rex::cvar::Query<bool>("pdz_custom_reticle")) next |= Reticle;
  if (rex::cvar::Query<bool>("pdz_custom_scope")) next |= Scope;
  // The generated secondary-sprite hook uses AdsReticle to consume a
  // replacement. A scope needs that hook even with custom ADS art off.
  if (next & Scope) next |= AdsReticle;
  if (REXCVAR_GET(pdz_custom_ads_reticle)) next |= AdsReticle | DrawAdsArt;
  if ((next & DrawAdsArt) && REXCVAR_GET(pdz_ads_reticle_dot)) next |= AdsDot;
  ads_scale.store(float(REXCVAR_GET(pdz_ads_reticle_scale)),std::memory_order_relaxed);
  if(REXCVAR_GET(pdz_hide_stock_hud))next|=HideAll;
  if(REXCVAR_GET(pdz_hide_stock_meters))next|=HideMeters;
  if(REXCVAR_GET(pdz_hide_interaction_prompts))next|=HidePrompts;
  if(REXCVAR_GET(pdz_auto_hide_updates))next|=FadeUpdates;
  if(REXCVAR_GET(pdz_classic_hud_hide_objective))next|=HideObjectives;
  if(!(next&Reticle)&&REXCVAR_GET(pdz_hide_original_crosshair))next|=HideCursor|Reticle;

  const auto type=REXCVAR_GET(pdz_crosshair_style);
  style=type=="dot"?Dot:type=="outlined_dot"?OutlineDot:type=="circle"?Circle:
        type=="cross_dot"?CrossDot:type=="chevron"?Chevron:Cross;
  arm=float(REXCVAR_GET(pdz_crosshair_size));gap=float(REXCVAR_GET(pdz_crosshair_gap));
  thickness=float(REXCVAR_GET(pdz_crosshair_thickness));outline=float(REXCVAR_GET(pdz_crosshair_outline));
  tint=(uint32_t(REXCVAR_GET(pdz_crosshair_opacity))<<24)|(uint32_t(REXCVAR_GET(pdz_crosshair_red))<<16)|
       (uint32_t(REXCVAR_GET(pdz_crosshair_green))<<8)|uint32_t(REXCVAR_GET(pdz_crosshair_blue));
  hideHealth=REXCVAR_GET(pdz_health_auto_hide);
  healthDelay=float(REXCVAR_GET(pdz_health_hide_delay));
  autoHide=REXCVAR_GET(pdz_ammo_auto_hide);delay=float(REXCVAR_GET(pdz_ammo_hide_delay));
  ammoSize=float(REXCVAR_GET(pdz_ammo_hud_scale));
  revision.fetch_add(1,std::memory_order_relaxed);
  features.store(next, std::memory_order_relaxed);
}
}

void Initialize() {
  static const bool registered = [] {
    std::ifstream font(utils::SettingsDir()/"pd_numeric.pdnf",std::ios::binary);
    if(font)ReadNumbers(font);
    for (const auto name : {"pdz_custom_hud",
        "pdz_health_auto_hide",
        "pdz_health_hide_delay",
        "pdz_custom_reticle",
        "pdz_custom_ads_reticle",
        "pdz_ads_reticle_dot",
        "pdz_ads_reticle_scale",
        "pdz_custom_scope",
        "pdz_crosshair_style",
        "pdz_crosshair_size",
        "pdz_crosshair_gap",
        "pdz_crosshair_thickness",
        "pdz_crosshair_outline",
        "pdz_crosshair_opacity",
        "pdz_crosshair_red",
        "pdz_crosshair_green",
        "pdz_crosshair_blue",
        "pdz_hide_stock_hud",
        "pdz_hide_stock_meters",
        "pdz_hide_original_crosshair",
        "pdz_hide_interaction_prompts",
        "pdz_auto_hide_updates",
        "pdz_classic_hud_hide_objective",
        "pdz_ammo_auto_hide",
        "pdz_ammo_hide_delay",
        "pdz_ammo_hud_scale"})
      rex::cvar::RegisterChangeCallback(name, [](std::string_view, std::string_view) {
        PublishOptions();
      });
    return true;
  }();
  (void)registered;
  PublishOptions();
}

void ClearReplacement() { replaced_object = 0; }
bool ConsumeReplacement(uint32_t object) {
  const bool replaced = object && replaced_object == object;
  ClearReplacement();
  return replaced;
}

bool Draw(const PPCContext& ctx, uint8_t* base, uint32_t object, uint32_t view,
          uint32_t flags, bool point_valid, float point_x, float point_y) {
  if(!(flags&(Status|Reticle|Scope|AdsReticle|Impact)))return false;
  if(flags==Impact && !impact::active.load(std::memory_order_relaxed))return false;
  Guest::ReadCache reads;
  Guest g{base, &reads};
  if (!g.Access(view, 104) || !g.Access(object, 60)) return false;
  const View viewport{g.Float(view + 88), g.Float(view + 92), g.Float(view + 96),
                      g.Float(view + 100)};
  const auto [left, top, width, height] = viewport;
  if (!std::isfinite(left) || !std::isfinite(top) || !std::isfinite(width) ||
      !std::isfinite(height) || width < 32 || height < 32 || width > 16384 ||
      height > 16384) return false;
  const auto root = g.Pointer(0x82E35468, 0x3BC);
  const auto player = root ? g.Pointer(root + 0x3B8, 0x2010) : 0;
  if (!player || g.Word(player) != 0x820C93A0 || base[player + 0x16A3]) return false;
  const auto primary = g.Word(player + 4080);
  const auto weapon = primary ? primary : g.Word(player + 4076);
  if (!g.Access(weapon, 1280) || g.Word(weapon + 92) != player ||
      g.Word(weapon + 1276) != object) return false;
  const auto camera = g.Pointer(0x82D68320, 0x540);
  const auto mode = camera ? g.Pointer(camera + 0x53C, 12) : 0;
  if (!mode || base[mode + 11] != 0 || base[player + 0x16B9]) return false;

  const float ads = g.Float(player + 6416);
  const bool point = point_valid && std::isfinite(ads) && std::isfinite(point_x) &&
      std::isfinite(point_y) && point_x >= left && point_x <= left + width &&
      point_y >= top && point_y <= top + height;
  const bool aiming=std::isfinite(ads)&&ads>.001f;
  bool scoped=false;
  float zoom=1.f;
  if((flags&Scope)&&scopeState.weapon==weapon&&aiming==scopeState.large&&
     Clock::now()-scopeState.seen<std::chrono::milliseconds(100)&&g.Access(0x820EC228,4)){
    const float normal=g.Float(0x820EC228),current=g.Float(camera+0x440);
    if(std::isfinite(normal)&&std::isfinite(current)&&normal>0&&current>0){
      scoped=true;
      zoom=std::clamp(normal/current,1.f,100.f);
      if(aiming)scopeState.zoom=zoom;
    }
  }
  const bool ads_reticle = (flags & DrawAdsArt) && aiming;
  const bool hide=(flags&HideCursor)&&point&&!aiming;
  const bool reticle=((flags&Reticle)&&point&&!aiming&&!hide)||ads_reticle;
  const float scale=std::max(.25f,std::min(width/1280.f,height/720.f));
  struct StatusCache {
    StatusValues values,last;
    DamageDisplay damage;
    std::optional<View> view;
    uint32_t weapon=0;
    unsigned version=0;
    Clock::time_point changed{};
    Batch batch;
  };
  static thread_local StatusCache status;
  static thread_local Batch sight;
  unsigned count=0;
  if(flags&Status){
    auto values=ReadStatus(g,player,weapon);
    // Same local stance check as fixes/aim_fixes.cpp. Keep the native
    // indicator when stock widgets are visible.
    values.crouched=(flags&HideAll)&&g.Float(player+5764)<0.f;
    const auto version=revision.load(std::memory_order_relaxed);
    const bool hideAmmo=autoHide.load(std::memory_order_relaxed);
    const bool healthTimed=hideHealth.load(std::memory_order_relaxed);
    const auto now=(hideAmmo||healthTimed)?Clock::now():Clock::time_point{};
    if(healthTimed){
      if(!status.damage.Visible(player,values,now,healthDelay.load(std::memory_order_relaxed))){
        values.health_valid=false;
        values.health=values.recovery=values.shield=0;
      }
    }else status.damage.valid=false;
    if(hideAmmo){
      if(status.weapon!=weapon||status.version!=version||values.function!=status.last.function||values.loaded!=status.last.loaded||
         values.reserve!=status.last.reserve||values.capacity!=status.last.capacity)
        status.changed=now;
      status.last=values;
      if(now-status.changed>std::chrono::duration<float>(delay.load()))values.capacity=0;
    }
    if(status.view!=viewport||status.values!=values||status.version!=version){
      BuildStatus(status.batch,values,viewport,scale,ammoSize.load());
      status.view=viewport;status.values=values;status.version=version;
    }
    status.weapon=weapon;
    count=status.batch.size;
  }
  sight.size=0;
  const float x=point?point_x:left+width*.5f,y=point?point_y:top+height*.5f;
  if(scoped)BuildScope(sight,viewport,x,y,aiming,zoom,scopeState.zoom);
  float cursorX=x,cursorY=y;
  // Same HUD batch as the sight. Never project a stale hit onto scoped ADS.
  if((flags&Impact)&&!aiming&&!scoped&&!hide&&point&&REXCVAR_GET(pdz_wall_marker)&&
     impact::active.load(std::memory_order_acquire)==player) {
    impact::Sample sample;
    {
      std::lock_guard lock(impact::guard);
      sample=impact::hit;
    }
    const auto display=g.Pointer(0x82D6B2BC,112);
    const auto lens=g.Pointer(camera+60,104);
    if(impact::Fresh(sample,player)&&display&&lens) {
      std::array<float,16> matrix;
      for(unsigned i=0;i<16;++i)matrix[i]=g.Float(camera+0x400+i*4);
      const auto dw=g.Float(display+104),dh=g.Float(display+108);
      const auto lensW=g.Float(lens+96),lensH=g.Float(lens+100);
      float sx,sy;
      if(dw>0&&dh>0&&lensW>0&&lensH>0&&impact::Project(sample.point,matrix,g.Float(lens+68),
          (lensW/lensH)*(dh/dw)*g.Float(lens+72),sx,sy)){
        const float px=left+width*(.5f+.5f*sx),py=top+height*(.5f-.5f*sy);
        if(std::hypot(px-x,py-y)>5*scale){
          if(reticle) {
            cursorX=px;cursorY=py;
            sight.Rect(x-2*scale,y-2*scale,4*scale,4*scale,0x90dedede);
          } else {
            sight.Rect(px-3*scale,py-3*scale,6*scale,6*scale,0xcc111111);
            sight.Rect(px-2*scale,py-2*scale,4*scale,4*scale,0xffffb452);
          }
        }
      }
    }
  }
  if(reticle&&!(scoped&&aiming))
    BuildReticle(sight,cursorX,cursorY,ads_reticle?scale*ads_scale.load(std::memory_order_relaxed):scale,
                  ads_reticle&&(flags&AdsDot));
  const unsigned total=count+sight.size;
  if(!total||total>max_vertices){
    if(hide)replaced_object=object;
    return hide;
  }

  // CB18 has already saved the native device state. It restores it after this
  // callback. Frame-local scratch is outside its saved register area.
  const uint32_t caller_sp = ctx.r1.u32;
  const uint32_t space=total<=640?0x3000u:0x7000u;
  if (caller_sp < space+0x2000 || !g.Access(caller_sp + 80, 4) || !g.Word(caller_sp + 80))
    return false;
  const uint32_t scratch = (caller_sp - space) & ~15u;
  const uint32_t native_context = scratch + 256;
  const uint32_t vertices = scratch + 512;
  if (!g.Access(scratch - 0x1000, space+0x1000, true)) return false;
  const auto device = g.Pointer(device_slot, 13664);
  if (!device || !g.Access(vertex_row, 16) || !g.Access(pixel_row, 8) ||
      g.Word(vertex_row) != 0x820750B8 || g.Word(vertex_row + 4) != 0x82075094 ||
      g.Word(pixel_row) != 0x82075A00) return false;

  g.reads = nullptr;  // Native calls can write or allocate.
  PPCContext call = ctx;
  call.r1.u32 = scratch;
  g.Store(scratch, caller_sp);
  if (!g.Word(vertex_row + 8) || !g.Word(vertex_row + 12)) sub_8273B798(call, base);
  if (!g.Word(pixel_row + 4)) sub_8273B828(call, base);
  const auto vs = g.Pointer(vertex_row + 8, 592);
  const auto declaration = g.Pointer(vertex_row + 12, 60);
  const auto ps = g.Pointer(pixel_row + 4, 52);
  if (!vs || !declaration || !ps) return false;

  std::memset(base + native_context, 0, 164);
  call.r3.u32 = native_context;
  call.r4.u32 = vs;
  call.r5.u32 = ps;
  sub_8225EAE8(call, base);
  g.Store(native_context + 160, vertices);
  call.r3.u32 = native_context;
  call.r4.u32 = 2;
  call.r5.u32 = total;
  sub_8225EC98(call, base);
  call.r3.u32 = device;
  call.r4.u32 = declaration;
  sub_826D46F8(call, base);

  if (count) std::memcpy(base + vertices, status.batch.vertices.data(), count * sizeof(Vertex));
  if (sight.size)
    std::memcpy(base + vertices + count * sizeof(Vertex), sight.vertices.data(),
                sight.size * sizeof(Vertex));
  call.r3.u32 = device;
  call.r4.u32 = 4;  // D3DPT_TRIANGLELIST on this guest device.
  call.r5.u32 = total;
  call.r6.u32 = vertices;
  call.r7.u32 = sizeof(Vertex);
  sub_826D9D10(call, base);
  if(scoped&&call.r3.u32)scopeState.drawn=Clock::now();
  const bool replaced=hide||((reticle||(scoped&&aiming))&&call.r3.u32!=0);
  if (replaced) replaced_object = object;
  return replaced;
}
}
