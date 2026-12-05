#pragma once

#include "console_detect.h"

#include <algorithm>
#include <cstdint>

namespace longan {

struct dashboard_extent {
  unsigned width, height;
  bool operator==(const dashboard_extent&) const = default;
};

// Budget only the procedural background. Direct2D and the swapchain still
// use the launcher resolution.
constexpr dashboard_extent dashboard_background_extent(
    xbox_console_generation generation, unsigned width, unsigned height) {
  using generation_id = xbox_console_generation;
  const unsigned max_height = generation == generation_id::xbox_one_x ? 540 :
      (generation == generation_id::xbox_one || generation == generation_id::xbox_one_s) ? 360 : 0;
  if (!max_height || !width || !height) return {width, height};
  const unsigned max_width = max_height * 16 / 9;
  if (width <= max_width && height <= max_height) return {width, height};
  if (uint64_t(width) * max_height > uint64_t(height) * max_width)
    return {max_width, std::max(1u, unsigned(uint64_t(height) * max_width / width))};
  return {std::max(1u, unsigned(uint64_t(width) * max_height / height)), max_height};
}

constexpr unsigned dashboard_background_fps(xbox_console_generation generation,
                                             unsigned requested, bool focused) {
  if (!focused) return std::min(5u, requested);
  using generation_id = xbox_console_generation;
  switch (generation) {
    case generation_id::xbox_one:
    case generation_id::xbox_one_s:
    case generation_id::xbox_one_x: return std::min(30u, requested);
    default: return requested;
  }
}

struct dashboard_background_clock {
  double next = 0;
  unsigned previous_fps = 0;
  bool valid = false;

  bool refresh(double now, unsigned fps, bool changed) {
    const bool reset = !valid || changed || fps != previous_fps;
    // Keep the cadence anchored when a 59.94 Hz present is slightly early.
    if (!reset && (!fps || now + 0.0005 < next)) return false;
    valid = true;
    previous_fps = fps;
    if (fps) {
      const double period = 1.0 / fps;
      next = reset || now >= next + period ? now + period : next + period;
    }
    return true;
  }
};

} // namespace longan
