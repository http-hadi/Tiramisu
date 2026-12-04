#pragma once
#include "dashboard_motion.h"
#include <charconv>
#include <filesystem>
#include <string_view>
#include <cstdio>
#include <string>
#ifdef _WIN32
#include <windows.h>
#include <fileapifromapp.h>
#endif
namespace longan::motion {
inline std::string store_root;
inline std::string slot_path(int slot) {
  return store_root + "/dashboard-motion-" +
         (slot == 0 ? std::string("active") : std::to_string(slot)) + ".ini";
}
inline bool read_config(int slot, Config& out) {
  if (store_root.empty() || slot < 0 || slot > 3)
    return false;
  FILE* file = fopen(slot_path(slot).c_str(), "rb");
  if (!file)
    return false;
  char data[640]{};
  auto length = fread(data, 1, sizeof(data) - 1, file);
  const bool valid = feof(file) && !ferror(file);
  fclose(file);
  if (!valid || !length)
    return false;
  std::string_view text(data, length);
  constexpr std::string_view header = "TiramisuMotion 2\n";
  bool legacy = text.starts_with("TiramisuMotion 1\n");
  if (!legacy && !text.starts_with(header))
    return false;
  text.remove_prefix(header.size());
  Config value;
  for (const auto& f : fields) {
    if (legacy && f.member == &Config::theme)
      break;
    int n = 0;
    auto parsed = std::from_chars(text.data(), text.data() + text.size(), n);
    if (parsed.ec != std::errc{} || parsed.ptr == text.data() + text.size() ||
        *parsed.ptr != '\n' || n < f.lo || n > f.hi)
      return false;
    text.remove_prefix(parsed.ptr - text.data() + 1);
    value.*f.member = n;
  }
  if (!text.empty())
    return false;
  out = value;
  return true;
}
inline bool write_config(int slot, Config c) {
  if (store_root.empty() || slot < 0 || slot > 3)
    return false;
  validate(c);
  const auto path = slot_path(slot), tmp = path + ".tmp";
  FILE* file = fopen(tmp.c_str(), "wb");
  if (!file)
    return false;
  bool ok = fputs("TiramisuMotion 2\n", file) >= 0;
  for (const auto& f : fields) ok = ok && fprintf(file, "%d\n", c.*f.member) > 0;
  ok = fclose(file) == 0 && ok;
#ifdef _WIN32
  if (ok) {
    auto native = [](const std::string& s) {
      return std::filesystem::path(std::u8string(s.begin(), s.end()));
    };
    auto dest = native(path), temp = native(tmp);
    ok = ReplaceFileFromAppW(dest.c_str(), temp.c_str(), nullptr, 0, nullptr, nullptr) != 0;
    if (!ok && GetLastError() == ERROR_FILE_NOT_FOUND)
      ok = MoveFileFromAppW(temp.c_str(), dest.c_str()) != 0;
  }
#else
  if (ok)
    ok = rename(tmp.c_str(), path.c_str()) == 0;
#endif
  if (!ok)
    remove(tmp.c_str());
  return ok;
}
}  // namespace longan::motion
