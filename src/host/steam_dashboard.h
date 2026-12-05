#pragma once

#include <cstdint>
#include <string>

namespace longan {

class steam_dashboard {
  uint64_t next_view_update_ = 0, next_social_tick_ = 0;
  uint64_t library_revision_ = UINT64_MAX, last_notification_ = 0;
  std::string sign_in_qr_;

 public:
  void tick_connection(uint64_t now_ms);
  void update(uint64_t now_ms, bool quick_menu);
  const std::string& sign_in_qr() const { return sign_in_qr_; }
};

} // namespace longan
