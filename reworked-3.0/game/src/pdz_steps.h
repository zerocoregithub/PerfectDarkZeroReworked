#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
namespace pdz {
// Normalized position within the weapon's own magnification range. Do not
// synthesize LT or alter aim/cover intent; replace only zoom-pressure input.
struct DpadZoom {
  static constexpr double minimum = 1./3.;
  int stage = 2;
  double position = 0;
  int previous = 0;
  bool active = false;
  bool initialized = false;

  void EndGesture() { active = false; previous = 0; }

  double Update(bool enabled, bool aiming, bool gameplay, bool left, bool right,
                double native_position, double dt, double easing = .08, int wheel = 0) {
    if (!enabled || !aiming || !gameplay || !std::isfinite(dt) || dt < 0 || dt > .25) {
      EndGesture();
      return native_position;
    }
    if (!initialized) {
      position = 0.; stage = 2;
      initialized = true;
    }
    if(!active) position=0.;
    active = true;
    stage=std::clamp(stage+std::clamp(wheel,-3,3),1,3);
    const int direction = left == right ? 0 : right ? 1 : -1;
    // One stage per press; holding a direction never skips an intermediate step.
    if(direction && direction!=previous) stage=std::clamp(stage+direction,1,3);
    previous = direction;
    const double target=stage/3.;
    const double weight=std::isfinite(easing)&&easing>0 ? -std::expm1(-dt/easing) : 1.;
    position=std::lerp(position,target,weight);
    return position;
  }
};
// Fixed inventory avoids allocation in the guest input path.
struct StepMemory {
  DpadZoom zoom;
  uint32_t player=0,gun=0;
  struct Entry{uint32_t gun=0;int stage=2;};
  Entry slots[16]{};
  unsigned next=0;
  DpadZoom& Select(uint32_t p,uint32_t weapon){
    if(player!=p){*this={};player=p;}
    if(gun!=weapon){
      if(gun){
        Entry* dst=nullptr;
        for(auto& e:slots)if(e.gun==gun)dst=&e;
        if(!dst)dst=&slots[next++%16];
        *dst={gun,zoom.stage};
      }
      gun=weapon;zoom={};
      for(auto& e:slots)if(e.gun==gun){zoom.stage=e.stage;zoom.initialized=true;}
    }
    return zoom;
  }
};
}
