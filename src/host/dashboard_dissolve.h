#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace longan::motion {

inline constexpr unsigned dissolve_columns = 32;
inline constexpr unsigned dissolve_rows = 18;
inline constexpr unsigned dissolve_frames = 20;
inline constexpr float dissolve_duration = 0.33f;

inline unsigned dissolve_frame(float elapsed) {
  if (elapsed >= dissolve_duration) return dissolve_frames;
  return std::min(dissolve_frames - 1,
                  static_cast<unsigned>(std::max(0.0f, elapsed) *
                                        dissolve_frames / dissolve_duration));
}

// At each step, reveal the same cells that the original rectangle loop
// would reveal at that point in time. Store the steps in one texture.
constexpr auto dissolve_atlas(uint32_t premultiplied_ink) {
  constexpr unsigned tiles = dissolve_columns * dissolve_rows;
  std::array<uint32_t, tiles * dissolve_frames> pixels{};
  for (unsigned frame = 0; frame < dissolve_frames; ++frame) {
    for (unsigned tile = 0; tile < tiles; ++tile) {
      const uint32_t priority = (uint32_t(tile + 1) * 2654435761u) >> 24;
      if (priority * dissolve_frames >= frame * 256u)
        pixels[frame * tiles + tile] = premultiplied_ink;
    }
  }
  return pixels;
}

} // namespace longan::motion
