// Live game-needs feed: parsed overlay over the baked needs table.
// See needs_live.h. The parser is a minimal reader for the flat feed
// schema only (objects with string / string-array / uint fields) — it is
// deliberately not a general JSON parser, and any malformed input yields
// "no live rows" instead of an error.
#include "needs_live.h"

#include "engine_synthesizer.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {
struct live_row {
  std::string key;
  std::string name;
  std::string engine_detail;
  std::string scripting;
  bool anticheat = false;
  std::string runtimes;
  std::string shims;
  std::string notes;
  std::string sources;
  std::string aliases;
  std::string dll_overrides;
  std::string env_flags;
  uint32_t appid = 0;
};

std::string g_cache_path;
std::vector<live_row> g_rows;
std::filesystem::file_time_type g_mtime{};
uintmax_t g_size = 0;
bool g_loaded = false;

std::string live_norm(const char* s) {
  std::string out;
  if (!s) return out;
  for (const char* p = s; *p; ++p) {
    char c = *p;
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out += c;
  }
  return out;
}

bool alias_matches(const live_row& row, const std::string& key) {
  std::string_view list(row.aliases);
  while (!list.empty()) {
    const auto end = list.find(',');
    if (key == list.substr(0, end)) return true;
    if (end == std::string_view::npos) break;
    list.remove_prefix(end + 1);
  }
  return false;
}

void skip_ws(std::string_view& in) {
  const auto n = in.find_first_not_of(" \t\r\n");
  in.remove_prefix(n == std::string_view::npos ? in.size() : n);
}

bool parse_json_string(std::string_view& in, std::string& out) {
  skip_ws(in);
  if (in.empty() || in[0] != '"') return false;
  in.remove_prefix(1);
  out.clear();
  while (!in.empty()) {
    char c = in[0];
    in.remove_prefix(1);
    if (c == '"') return true;
    if (c == '\\' && !in.empty()) {
      char e = in[0];
      in.remove_prefix(1);
      switch (e) {
        case 'n': out += '\n'; break;
        case 't': out += '\t'; break;
        case 'r': out += '\r'; break;
        case 'u':
          if (in.size() >= 4) in.remove_prefix(4);
          out += '?';
          break;
        default: out += e; break;
      }
      continue;
    }
    out += c;
  }
  return false;
}

// Find "key" : value inside obj; on success val starts at the value.
bool find_value(std::string_view obj, const char* key, std::string_view& val) {
  std::string pat = std::string("\"") + key + "\"";
  size_t pos = obj.find(pat);
  if (pos == std::string_view::npos) return false;
  std::string_view rest = obj.substr(pos + pat.size());
  skip_ws(rest);
  if (rest.empty() || rest[0] != ':') return false;
  rest.remove_prefix(1);
  skip_ws(rest);
  val = rest;
  return true;
}

bool key_string(std::string_view obj, const char* key, std::string& out) {
  std::string_view val;
  if (!find_value(obj, key, val)) return false;
  return parse_json_string(val, out);
}

bool key_string_array(std::string_view obj, const char* key, std::string& csv) {
  std::string_view val;
  if (!find_value(obj, key, val)) return false;
  if (val.empty() || val[0] != '[') return false;
  val.remove_prefix(1);
  csv.clear();
  while (true) {
    skip_ws(val);
    if (val.empty()) return false;
    if (val[0] == ']') return true;
    std::string item;
    if (!parse_json_string(val, item)) return false;
    if (!csv.empty()) csv += ',';
    csv += item;
    skip_ws(val);
    if (!val.empty() && val[0] == ',') {
      val.remove_prefix(1);
      continue;
    }
    if (!val.empty() && val[0] == ']') return true;
    return false;
  }
}

bool key_uint(std::string_view obj, const char* key, uint32_t& out) {
  std::string_view val;
  if (!find_value(obj, key, val)) return false;
  uint64_t n = 0;
  size_t i = 0;
  while (i < val.size() && val[i] >= '0' && val[i] <= '9') {
    n = n * 10 + (uint64_t)(val[i] - '0');
    if (n > 0xffffffffULL) return false;
    ++i;
  }
  if (i == 0) return false;
  out = (uint32_t)n;
  return true;
}

bool parse_feed(const std::string& text, std::vector<live_row>& rows) {
  std::string_view in(text);
  skip_ws(in);
  if (in.empty() || in[0] != '[') return false;
  in.remove_prefix(1);
  while (true) {
    skip_ws(in);
    if (in.empty()) return false;
    if (in[0] == ']') return true;
    if (in[0] == ',') {
      in.remove_prefix(1);
      continue;
    }
    if (in[0] != '{') return false;
    size_t depth = 0;
    bool in_str = false;
    bool esc = false;
    size_t end = std::string_view::npos;
    for (size_t i = 0; i < in.size(); ++i) {
      char c = in[i];
      if (in_str) {
        if (esc) esc = false;
        else if (c == '\\') esc = true;
        else if (c == '"') in_str = false;
        continue;
      }
      if (c == '"') in_str = true;
      else if (c == '{') ++depth;
      else if (c == '}') {
        if (--depth == 0) {
          end = i;
          break;
        }
      }
    }
    if (end == std::string_view::npos) return false;
    std::string_view obj = in.substr(0, end + 1);
    in.remove_prefix(end + 1);
    live_row row;
    if (!key_string(obj, "game", row.name)) continue;
    row.key = live_norm(row.name.c_str());
    if (row.key.empty()) continue;
    key_string(obj, "engine_detail", row.engine_detail);
    key_string(obj, "scripting", row.scripting);
    key_string(obj, "notes", row.notes);
    key_string_array(obj, "runtimes", row.runtimes);
    key_string_array(obj, "shims", row.shims);
    key_string_array(obj, "sources", row.sources);
    key_string_array(obj, "aliases", row.aliases);
    key_string_array(obj, "dll_overrides", row.dll_overrides);
    key_string_array(obj, "env_flags", row.env_flags);
    std::string ac;
    if (key_string(obj, "anticheat", ac))
      row.anticheat = !(ac.empty() || ac == "none");
    key_uint(obj, "steam_appid", row.appid);
    rows.push_back(std::move(row));
  }
}

bool reload_if_changed() {
  if (g_cache_path.empty()) return false;
  std::error_code ec;
  const auto mt = std::filesystem::last_write_time(g_cache_path, ec);
  if (ec) {
    g_rows.clear();
    g_loaded = false;
    return false;
  }
  const auto sz = std::filesystem::file_size(g_cache_path, ec);
  if (ec) {
    g_rows.clear();
    g_loaded = false;
    return false;
  }
  if (g_loaded && mt == g_mtime && sz == g_size) return true;
  FILE* f = fopen(g_cache_path.c_str(), "rb");
  if (!f) {
    g_rows.clear();
    g_loaded = false;
    return false;
  }
  std::string text;
  char buf[8192];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
  fclose(f);
  std::vector<live_row> rows;
  if (!parse_feed(text, rows)) {
    g_rows.clear();
    g_loaded = false;
    return false;
  }
  g_rows.swap(rows);
  g_mtime = mt;
  g_size = sz;
  g_loaded = true;
  return true;
}
}  // namespace

void trt_needs_live_set_cache_path(const char* path) {
  g_cache_path = path ? path : "";
  g_rows.clear();
  g_loaded = false;
}

void trt_needs_live_reset_for_test() {
  g_cache_path.clear();
  g_rows.clear();
  g_loaded = false;
}

bool trt_needs_live_lookup(uint32_t appid, const char* game_name,
                           const char* exe_name, trt_game_needs* out) {
  if (!out) return false;
  if (!reload_if_changed()) return false;
  const live_row* hit = nullptr;
  if (appid) {
    for (const auto& row : g_rows) {
      if (row.appid == appid) {
        hit = &row;
        break;
      }
    }
    if (!hit) return false;
  }
  std::string key = hit ? std::string{} : live_norm(game_name);
  if (!key.empty()) {
    for (const auto& row : g_rows) {
      if (row.key == key || alias_matches(row, key)) {
        hit = &row;
        break;
      }
    }
  }
  if (!hit && exe_name) {
    std::string stem = exe_name;
    size_t slash = stem.find_last_of("/\\");
    if (slash != std::string::npos) stem = stem.substr(slash + 1);
    size_t dot = stem.find_last_of('.');
    if (dot != std::string::npos) stem = stem.substr(0, dot);
    key = live_norm(stem.c_str());
    if (!key.empty()) {
      for (const auto& row : g_rows) {
        if (row.key == key || alias_matches(row, key)) {
          hit = &row;
          break;
        }
      }
    }
  }
  if (!hit) return false;
  *out = trt_game_needs{};
  out->found = true;
  out->engine_detail = hit->engine_detail.c_str();
  out->scripting = hit->scripting.c_str();
  out->anticheat = hit->anticheat;
  out->runtimes = hit->runtimes.c_str();
  out->shims = hit->shims.c_str();
  out->notes = hit->notes.c_str();
  out->sources = hit->sources.c_str();
  out->dll_overrides = hit->dll_overrides.c_str();
  out->env_flags = hit->env_flags.c_str();
  return true;
}
