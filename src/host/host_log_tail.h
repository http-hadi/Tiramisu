#pragma once

#include <algorithm>
#include <cstring>
#include <deque>
#include <string>

namespace longan {

inline void copy_recent_log(const std::deque<std::string>& lines,
                            char* out, size_t cap, size_t max_lines) {
  if (!out || !cap) return;
  auto first = lines.size();
  size_t bytes = 0;
  while (first && lines.size() - first < max_lines) {
    const auto need = lines[first - 1].size() + 1;
    if (need > cap - 1 - bytes) break;
    bytes += need;
    --first;
  }
  size_t used = 0;
  if (first == lines.size() && !lines.empty() && max_lines) {
    used = std::min(cap - 1, lines.back().size());
    memcpy(out, lines.back().data(), used);
  }
  for (; first < lines.size(); ++first) {
    const auto& line = lines[first];
    memcpy(out + used, line.data(), line.size());
    used += line.size();
    out[used++] = '\n';
  }
  out[used] = '\0';
}

} // namespace longan
