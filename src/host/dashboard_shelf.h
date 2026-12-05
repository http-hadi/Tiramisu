#pragma once

#include "game_library.h"

#include <future>

namespace longan {

// UI-thread presenter for game and USB catalog changes. Mod discovery is the
// one disk-reading operation here and has a single worker at a time.
class dashboard_shelf {
  struct badge_result {
    uint64_t request;
    std::wstring text;
  };
  uint64_t games_revision_ = UINT64_MAX, volume_revision_ = UINT64_MAX;
  int selected_ = -1;
  bool inspector_open_ = false;
  uint64_t badge_request_ = 0, next_badge_ms_ = 0;
  std::future<badge_result> badge_job_;

  void refresh_usb();
  void refresh_badge(const std::string& state_dir, const game_entry& game,
                     uint64_t now_ms, bool changed, bool dirty);

 public:
  void update(const std::vector<game_entry>& games, uint64_t games_revision, int selected,
              const std::string& state_dir, bool show_inspector, bool badge_dirty, uint64_t now_ms);
};

} // namespace longan
