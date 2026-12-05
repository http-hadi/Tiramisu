#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <optional>

namespace longan {

// For uncoupled presents, target a fixed cadence without spending CPU time in
// a spin loop. VSync already paces its own presents.
class dashboard_present_pacer {
  using clock = std::chrono::steady_clock;
  clock::time_point next_{};
  int cap_ = 0;

 public:
  clock::time_point deadline(clock::time_point now, int cap) {
    if (cap <= 0) {
      cap_ = 0;
      return now;
    }

    const auto period = std::chrono::nanoseconds(1'000'000'000 / cap);
    if (cap_ != cap || now >= next_ + period) next_ = now;
    cap_ = cap;
    const auto target = next_;
    next_ += period;
    return std::max(now, target);
  }
};

struct dashboard_present_sample {
  double fps = 0;
  unsigned p95_ms = 0;
  double worst_ms = 0;
  unsigned over_50ms = 0;
};

// Count successful host presents. A game running for minutes must not become
// one gigantic dashboard frame when the user returns to the launcher.
class dashboard_present_meter {
  using clock = std::chrono::steady_clock;
  std::array<unsigned, 128> intervals_{};
  clock::time_point first_{}, previous_{};
  double worst_ms_ = 0;
  unsigned count_ = 0, over_50ms_ = 0;
  bool active_ = false;

 public:
  void pause() {
    if (active_) *this = {};
  }

  std::optional<dashboard_present_sample> record(clock::time_point now) {
    if (!active_) {
      first_ = previous_ = now;
      active_ = true;
      return std::nullopt;
    }
    const auto delta = now - previous_;
    previous_ = now;
    const double milliseconds = std::chrono::duration<double, std::milli>(delta).count();
    const auto bucket = std::clamp<int64_t>(std::chrono::ceil<std::chrono::milliseconds>(delta).count(),
                                           1, intervals_.size());
    ++intervals_[bucket - 1];
    ++count_;
    if (milliseconds > 50) ++over_50ms_;
    worst_ms_ = std::max(worst_ms_, milliseconds);

    const double elapsed = std::chrono::duration<double>(now - first_).count();
    if (elapsed < 1) return std::nullopt;
    const unsigned rank = count_ - count_ / 20;
    unsigned cumulative = 0, p95 = 0;
    for (const auto n : intervals_) {
      ++p95;
      cumulative += n;
      if (cumulative >= rank) break;
    }
    const dashboard_present_sample sample{count_ / elapsed, p95, worst_ms_, over_50ms_};
    intervals_.fill(0);
    first_ = now;
    worst_ms_ = 0;
    count_ = over_50ms_ = 0;
    return sample;
  }
};

} // namespace longan
