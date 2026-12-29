// Third-person impact state shared by the camera, aim and native HUD.
#pragma once
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <cstdint>
struct PPCContext;
namespace pdz::impact {
using Clock=std::chrono::steady_clock;
using Vec=std::array<float,3>;
struct Sample {uint32_t owner=0; Vec point{}; Clock::time_point time{};};
inline std::atomic<uint32_t> active{};
inline std::mutex guard;
inline Sample eye,hit;
inline bool Fresh(const Sample& s,uint32_t owner) {
  return owner && s.owner==owner && Clock::now()-s.time<std::chrono::milliseconds(100);
}
inline void Camera(uint32_t owner,Vec origin={}) {
  if(!owner && !active.load(std::memory_order_relaxed))return;
  std::lock_guard lock(guard);
  if(!owner || !Fresh(eye,owner))hit={};
  eye={owner,origin,Clock::now()};
  active.store(owner,std::memory_order_release);
}
void Check(PPCContext&,uint8_t*,uint32_t,uint32_t,bool);
inline bool Project(const Vec& world,const std::array<float,16>& m,double fov,double aspect,
                    float& x,float& y) {
  if(!(fov>.01 && fov<3.14 && aspect>.01 && aspect<12))return false;
  double local[3]{};
  for(unsigned i=0;i<3;++i){
    local[i]=m[12+i];
    for(unsigned j=0;j<3;++j)local[i]+=double(world[j])*m[j*4+i];
  }
  if(!std::isfinite(local[2])||local[2]>=-.001)return false;
  const auto half=-local[2]*std::tan(fov*.5);
  x=float(local[0]/(half*aspect));y=float(local[1]/half);
  return std::abs(x)<=1 && std::abs(y)<=1;
}
}
