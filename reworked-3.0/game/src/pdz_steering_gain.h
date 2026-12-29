#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pdz::steering {
// Scope to the local native look update. A previous frame's device must
// never scale the player, split screen, auto-centering, or recoil.
struct Look {
  uint32_t view = 0;
  double gain = 1;
};
inline thread_local Look current;
inline double Sensitivity(uint32_t caller, double drone, double vehicle) {
  const double v = caller == 0x82530410 ? drone :
    (caller == 0x826660F4 || caller == 0x826767FC) ? vehicle : 1.;
  return std::isfinite(v) ? std::clamp(v, 0.25, 4.) : 1.;
}
inline void Scale(uint32_t view, double& delta) {
  if (view && current.view == view && current.gain != 1.)
    delta = static_cast<float>(delta * current.gain);
}
} // namespace pdz::steering
