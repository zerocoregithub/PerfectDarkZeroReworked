#pragma once
#include <cmath>
#include <numbers>

namespace pdz::fov {
// Express the stored vertical setting as its horizontal equivalent at 16:9.
// This stable reference keeps the displayed setting consistent across window
// sizes, letterboxing and display mode changes.
inline double Convert(double degrees, double aspect) {
  constexpr double radians_per_half_degree = std::numbers::pi / 360.;
  return std::atan(std::tan(degrees * radians_per_half_degree) * aspect) /
         radians_per_half_degree;
}
inline double Horizontal(double vertical) { return Convert(vertical, 16. / 9.); }
inline double Vertical(double horizontal) { return Convert(horizontal, 9. / 16.); }
}
