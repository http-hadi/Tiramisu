#pragma once

#include "dashboard_status.h"

#include <windows.h>
#include <xinput.h>
#include <winrt/windows.devices.power.h>
#include <winrt/Windows.Gaming.Input.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.System.Power.h>
#include <winrt/Windows.System.Threading.h>

#include <atomic>
#include <memory>

namespace longan {

// Battery APIs can call into system services. Sample on the WinRT pool and
// keep the render loop on its cached result even if a driver takes its time.
class dashboard_controller_battery {
  struct sample {
    std::atomic<bool> ready{false};
    controller_battery value;
  };

  static controller_battery read(int slot, bool single_pad) {
    controller_battery result;
    if (single_pad) {
      try {
        const auto pads = winrt::Windows::Gaming::Input::Gamepad::Gamepads();
        // WinRT does not expose XInput slot numbers. With several pads, use
        // the XInput reading that belongs to the actual launcher slot.
        if (pads.Size() == 1) {
          const auto report = pads.GetAt(0).TryGetBatteryReport();
          using winrt::Windows::System::Power::BatteryStatus;
          if (report && report.Status() != BatteryStatus::NotPresent) {
            const auto capacity = report.FullChargeCapacityInMilliwattHours();
            const auto remaining = report.RemainingCapacityInMilliwattHours();
            result.charging = report.Status() == BatteryStatus::Charging;
            if (remaining && capacity)
              result.percent = controller_battery_percent(remaining.Value(), capacity.Value());
            if (result.percent >= 0 || result.charging) return result;
          }
        }
      } catch (const winrt::hresult_error&) {
        // A console or controller can expose XInput without a WinRT report.
      }
    }

    using read_battery = DWORD (WINAPI *)(DWORD, BYTE, XINPUT_BATTERY_INFORMATION*);
    for (const auto* library : {L"XInputUap.dll", L"XInput1_4.dll"}) {
      const HMODULE module = GetModuleHandleW(library);
      if (!module) continue;
      const auto get = reinterpret_cast<read_battery>(GetProcAddress(module, "XInputGetBatteryInformation"));
      XINPUT_BATTERY_INFORMATION battery{};
      if (!get || get(static_cast<DWORD>(slot), BATTERY_DEVTYPE_GAMEPAD, &battery) != ERROR_SUCCESS)
        continue;
      if (battery.BatteryType == BATTERY_TYPE_WIRED) return {controller_power::wired};
      if (battery.BatteryType != BATTERY_TYPE_ALKALINE && battery.BatteryType != BATTERY_TYPE_NIMH)
        continue;
      switch (battery.BatteryLevel) {
        case BATTERY_LEVEL_EMPTY: return {controller_power::empty};
        case BATTERY_LEVEL_LOW: return {controller_power::low};
        case BATTERY_LEVEL_MEDIUM: return {controller_power::medium};
        case BATTERY_LEVEL_FULL: return {controller_power::full};
      }
    }
    return result;
  }

  int slot_ = -1;
  unsigned connected_ = 0;
  std::uint64_t next_poll_ = 0;
  controller_battery cached_;
  std::shared_ptr<sample> pending_;

 public:
  controller_battery update(int slot, unsigned connected, std::uint64_t now_ms) {
    if (slot_ != slot || connected_ != connected) {
      slot_ = slot;
      connected_ = connected;
      next_poll_ = 0;
      cached_ = {};
      pending_.reset();
    }
    if (slot_ < 0) return {};
    if (pending_ && pending_->ready.load(std::memory_order_acquire)) {
      cached_ = pending_->value;
      pending_.reset();
    }
    if (!pending_ && now_ms >= next_poll_) {
      next_poll_ = now_ms + 5000;
      try {
        auto work = std::make_shared<sample>();
        winrt::Windows::System::Threading::ThreadPool::RunAsync(
            [work, slot, single_pad = (connected == 1)](const auto&) {
              work->value = read(slot, single_pad);
              work->ready.store(true, std::memory_order_release);
            });
        pending_ = std::move(work);
      } catch (const winrt::hresult_error&) {
        cached_ = {};
      }
    }
    return cached_;
  }
};

}  // namespace longan
