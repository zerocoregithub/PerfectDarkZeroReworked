#pragma once
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace pdz::grip {
using Matrix = std::array<float,16>;
using Pose = std::array<Matrix,39>;
struct Pair { unsigned left,right; };
inline constexpr Pair pairs[] = {
  {1,2},{3,4},{5,8},{6,9},{7,10},{11,16},{12,17},{13,18},{14,19},{15,20},
  {21,26},{22,27},{23,28},{24,29},{25,30},{31,35},{32,36},{33,37},{34,38}
};
// The animation controller can refer to the gun track or its companion
// hand track. Keep the two lists paired and reject offhand actions.
constexpr bool Supported(std::string_view model,std::string_view clip) {
  constexpr std::string_view mp="aid_scenegraph_guns_",cp="aid_r1anim_guns_";
  if(!model.starts_with(mp)||!clip.starts_with(cp))return false;
  model.remove_prefix(mp.size());
  clip.remove_prefix(cp.size());
  const auto sep=clip.find('_');
  if(sep==clip.npos)return false;
  const auto gun=clip.substr(0,sep);
  clip.remove_prefix(sep+1);
  if(clip.ends_with("hands")||clip.ends_with("Hands")){
    clip.remove_suffix(5);
    if(clip.ends_with("_"))clip.remove_suffix(1);
  }
  const bool common=clip=="click"||clip=="idlelook";
  if(gun=="magnum"&&model=="magnum_fp_magnum")
    return common||clip=="idle1"||clip=="shootsingle";
  if(!common&&clip!="idle"&&clip!="shoot"){
    if(gun=="magsec")return model=="magsec_fp_magsec"&&clip=="shoot2";
    if(gun!="waltherp99" || (clip!="idleTwist"&&clip!="uprightidle1"&&
       clip!="transitionupright"&&clip!="transdown2"))return false;
  }
  return (gun=="waltherp99"&&model=="waltherp99_fp_waltherp99")||
         (gun=="falcon"&&model=="falcon_fp_falcon")||
         (gun=="magsec"&&model=="magsec_fp_magsec");
}
// Right index C is the last phalanx. Rotate around its own bind pivot
// towards the palm (-Y in bind space), keeping its joint exactly fixed.
// Limit flexion relative to index B so a curled firing pose isn't overbent.
inline bool CurlTip(Pose& p,const std::array<float,3>& pivot) {
  for(float v:pivot)if(!std::isfinite(v)||std::abs(v)>256.f)return false;
  auto& tip=p[35];
  const auto& parent=p[26];
  float dot=0,side=0;
  for(unsigned j=0;j<3;++j) {
    dot+=tip[j]*parent[j];
    side+=tip[j]*parent[4+j];
  }
  if(dot<.5f)return false;
  const float angle=std::min(.2443461f,.6981317f-std::atan2(side,dot));
  if(angle<=.0001f)return false;
  const float c=std::cos(angle),s=std::sin(angle);
  for(unsigned j=0;j<3;++j){
    const float x=tip[j],y=tip[4+j];
    tip[j]=c*x+s*y;
    tip[4+j]=c*y-s*x;
    tip[12+j]+=pivot[0]*(x-tip[j])+pivot[1]*(y-tip[4+j]);
  }
  return true;
}
inline bool Support(Pose& p) {
  // Mirror the symmetric bind rig, then reflect across the palm in posed
  // wrist space. Two reflections preserve handedness for skinning.
  const auto& w=p[4];
  for(auto [l,r]:pairs){
    for(float a:p[r]) if(!std::isfinite(a)||std::abs(a)>1e6f)return false;
    for(int k=0;k<3;++k){
      float len=0;
      for(int j=0;j<3;++j)len+=p[r][4*k+j]*p[r][4*k+j];
      if(std::abs(len-1.f)>.08f)return false;
    }
  }
  constexpr float bind[]={-78.2227f,143.135f,-4.29247f};
  float wrist[3]{};
  for(int j=0;j<3;++j) {
    wrist[j]=w[12+j];
    for(int k=0;k<3;++k)wrist[j]+=bind[k]*w[4*k+j];
  }
  for(auto [l,r]:pairs){
    for(int i=0;i<4;++i){
      float v[3]{},normal=0;
      for(int j=0;j<3;++j){
        v[j]=(i==0?-1.f:1.f)*p[r][4*i+j]-(i==3?wrist[j]:0.f);
        normal+=v[j]*w[4+j];
      }
      for(int j=0;j<3;++j){
        // Offset in palm units so the support fingers sit below the trigger.
        p[l][4*i+j]=v[j]-2*normal*w[4+j]+
          (i==3?wrist[j]-1.5f*w[j]-6.6f*w[4+j]-4.2f*w[8+j]:0.f);
      }
      p[l][4*i+3]=p[r][4*i+3];
    }
  }
  return true;
}
constexpr uint32_t BeamMode(uint32_t mode,uint32_t effect,bool reflection,bool enabled) {
  return enabled && !reflection && effect==2 && (mode==1 || mode==2) ? 0u : mode;
}
}
void PDZ_SupportHand(uint8_t* base,uint32_t slot);
uint32_t PDZ_ThreatBeamMode(uint8_t* base,uint32_t mode,uint32_t view);
