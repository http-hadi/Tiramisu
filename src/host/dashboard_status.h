#pragma once

#include <cstdint>

namespace longan {

enum class dashboard_input { none, controller, keyboard_mouse };
enum class controller_power { unknown, wired, empty, low, medium, full };

struct controller_battery {
  controller_power power = controller_power::unknown;
  int percent = -1;
  bool charging = false;
};

constexpr int controller_battery_percent(int remaining, int capacity) {
  if (remaining < 0 || capacity <= 0) return -1;
  if (remaining >= capacity) return 100;
  return static_cast<int>((std::int64_t{remaining} * 100 + capacity / 2) / capacity);
}

constexpr dashboard_input dashboard_active_input(bool pad_connected, bool pad_active,
                                                bool keyboard_mouse_present) {
  if (pad_connected && (pad_active || !keyboard_mouse_present))
    return dashboard_input::controller;
  return keyboard_mouse_present ? dashboard_input::keyboard_mouse : dashboard_input::none;
}

}  // namespace longan
