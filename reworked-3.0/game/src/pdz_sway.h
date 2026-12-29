#pragma once
#include "pdz_input_math.h"

#include <atomic>

namespace pdz::sway {
inline constexpr uint32_t kWeaponPose = 1;
inline constexpr uint32_t kFreeAim = 2;
inline constexpr uint32_t kAdsFree = 4;
inline constexpr uint32_t kAdsPose = 8;
inline constexpr uint32_t kMotion = kWeaponPose|kFreeAim|kAdsFree;
extern std::atomic<uint32_t> settings_generation;

inline bool MovingAimEnabled() {
  return (settings_generation.load(std::memory_order_relaxed) & kMotion) != 0;
}

void Initialize();
void Reset();

// Called by the existing conditioned input step. Both input and returned
// camera motion are in degrees. Aim and pose remain on that gameplay thread.
input::Point Advance(uint32_t settings, uint8_t* base, uint32_t player,
                     bool eligible, input::Point turn, double seconds, bool direct_input = true);
input::Point MouseTurn(uint8_t*,uint32_t,input::Point,double);
void AdjustRay(uint8_t* base, uint32_t player, uint32_t native_point,
               double& x, double& y);
void AdjustCursor(uint8_t* base, uint32_t player, uint32_t weapon,
                  double& x, double& y);
void AdjustFireAxis(uint8_t* base, uint32_t player, double& value, bool vertical);
void AdjustViewmodel(uint8_t* base, uint32_t player, double& vertical, double& horizontal);

// Project a bounded angular cursor displacement into the existing viewport.
// The remaining angle continues through the existing camera path.
inline double SplitAxis(double delta, double tangent, double limit, double& point) {
  constexpr double radians = 3.14159265358979323846 / 180.;
  const double previous = std::atan(point * tangent);
  const double edge = std::atan(limit * tangent);
  const double bounded = std::clamp(previous + delta * radians, -edge, edge);
  point = std::tan(bounded) / tangent;
  return delta - (bounded - previous) / radians;
}
}

namespace pdz::assist {
extern std::atomic<bool> enabled;
void Initialize();
void Begin(uint8_t* base,uint32_t assist);
void Expand(uint8_t* base,uint32_t assist,uint32_t target,uint32_t rectangle,double x,double y);
void End(uint8_t* base,uint32_t assist,bool applied);
bool Active(uint32_t assist);
bool OwnsPoint(uint32_t player);
}

namespace pdz::assist {
bool Block(uint8_t*,uint32_t);
double Strength(uint8_t*,uint32_t);
}
