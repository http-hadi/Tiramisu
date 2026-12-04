#pragma once
#include "dashboard_motion.h"
namespace longan::motion {
// A bounded semi-Lagrangian velocity grid with Jacobi pressure projection.
// The pixel shader reconstructs the field between cells.
struct Flow {
  struct Vec {
    float x = 0, y = 0;
  };
  std::array<Vec, 96> cells{};
  float lastX = .5f, lastY = .5f;
  static int index(int x, int y) { return std::clamp(y, 0, 7) * 12 + std::clamp(x, 0, 11); }
  Vec sample(float x, float y) const {
    x = std::clamp(x, 0.f, 11.f);
    y = std::clamp(y, 0.f, 7.f);
    int i = int(x), j = int(y);
    float fx = x - i, fy = y - j;
    Vec r{};
    for (int b = 0; b < 2; b++)
      for (int a = 0; a < 2; a++) {
        float w = (a ? fx : 1 - fx) * (b ? fy : 1 - fy);
        auto v = cells[index(i + a, j + b)];
        r.x += v.x * w;
        r.y += v.y * w;
      }
    return r;
  }
  void tick(float dt, float t, float px, float py) {
    auto next = cells;
    for (int y = 0; y < 8; y++)
      for (int x = 0; x < 12; x++) {
        int i = index(x, y);
        auto v = sample(x - cells[i].x * dt * 8, y - cells[i].y * dt * 8);
        float dx = float(x) / 11 - px, dy = float(y) / 7 - py,
              w = std::exp(-20 * (dx * dx + dy * dy));
        next[i] = {
            v.x * (1 - .6f * dt) + w * (px - lastX) * 2 + dt * .23f * std::sin(y * .7f + t * .3f),
            v.y * (1 - .6f * dt) + w * (py - lastY) * 2 + dt * .23f * std::cos(x * .5f - t * .27f)};
      }
    cells = next;
    lastX = px;
    lastY = py;
    std::array<float, 96> pressure{}, temp{}, div{};
    for (int y = 0; y < 8; y++)
      for (int x = 0; x < 12; x++)
        div[index(x, y)] = .5f * (cells[index(x + 1, y)].x - cells[index(x - 1, y)].x +
                                  cells[index(x, y + 1)].y - cells[index(x, y - 1)].y);
    for (int k = 0; k < 5; k++) {
      for (int y = 0; y < 8; y++)
        for (int x = 0; x < 12; x++)
          temp[index(x, y)] =
              .25f * (pressure[index(x - 1, y)] + pressure[index(x + 1, y)] +
                      pressure[index(x, y - 1)] + pressure[index(x, y + 1)] - div[index(x, y)]);
      pressure.swap(temp);
    }
    for (int y = 0; y < 8; y++)
      for (int x = 0; x < 12; x++) {
        auto& v = cells[index(x, y)];
        v.x -= .5f * (pressure[index(x + 1, y)] - pressure[index(x - 1, y)]);
        v.y -= .5f * (pressure[index(x, y + 1)] - pressure[index(x, y - 1)]);
        if (x == 0 || x == 11)
          v.x = 0;
        if (y == 0 || y == 7)
          v.y = 0;
      }
  }
};
}  // namespace longan::motion
