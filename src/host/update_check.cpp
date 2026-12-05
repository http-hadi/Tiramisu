// tiramisu/src/host/update_check.cpp
// In-app "new version available" check (see update_check.h).
//
// The fetch mirrors telemetry.cpp's upload: a detached std::thread that
// inits a WinRT multi-threaded apartment and drives the Windows.Web.Http
// client synchronously, swallowing every failure. The version parsing,
// feed extraction and show decision above it are platform-free.
#include "update_check.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include "host_log.h"
#include "settings.h"
#include "telemetry.h"

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Web.Http.h>
#include <winrt/windows.web.http.headers.h>
#endif

namespace longan {
namespace {

std::string strip_v_prefix(const std::string& tag) {
  if (!tag.empty() && (tag[0] == 'v' || tag[0] == 'V')) return tag.substr(1);
  return tag;
}

// Minimal JSON string-field extractor: finds "key", then the string value
// after its colon, decoding the standard escapes (including \uXXXX, with
// non-BMP / surrogate code points degrading to '?'). Good enough for the
// GitHub release payload, whose field order puts the release's own
// tag_name / name / html_url / body ahead of any nested duplicates.
// Returns false when the key or a well-formed string is absent.
bool json_extract_string(const std::string& json, const char* key,
                         std::string& out) {
  const std::string pat = std::string("\"") + key + "\"";
  size_t p = json.find(pat);
  if (p == std::string::npos) return false;
  p = json.find(':', p + pat.size());
  if (p == std::string::npos) return false;
  ++p;
  while (p < json.size() &&
         (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n'))
    ++p;
  if (p >= json.size() || json[p] != '"') return false;
  ++p;
  std::string val;
  while (p < json.size()) {
    const char c = json[p++];
    if (c == '"') {
      out = val;
      return true;
    }
    if (c == '\\') {
      if (p >= json.size()) return false;
      const char e = json[p++];
      switch (e) {
        case 'n': val += '\n'; break;
        case 'r': val += '\r'; break;
        case 't': val += '\t'; break;
        case 'b': val += '\b'; break;
        case 'f': val += '\f'; break;
        case '/': val += '/'; break;
        case '\\': val += '\\'; break;
        case '"': val += '"'; break;
        case 'u': {
          if (p + 4 > json.size()) return false;
          unsigned cp = 0;
          for (int i = 0; i < 4; ++i) {
            const char h = json[p++];
            cp <<= 4;
            if (h >= '0' && h <= '9') cp += (unsigned)(h - '0');
            else if (h >= 'a' && h <= 'f') cp += (unsigned)(h - 'a' + 10);
            else if (h >= 'A' && h <= 'F') cp += (unsigned)(h - 'A' + 10);
            else return false;
          }
          if (cp < 0x80) {
            val += (char)cp;
          } else if (cp < 0x800) {
            val += (char)(0xC0 | (cp >> 6));
            val += (char)(0x80 | (cp & 0x3F));
          } else if (cp >= 0xD800 && cp <= 0xDFFF) {
            val += '?';
          } else {
            val += (char)(0xE0 | (cp >> 12));
            val += (char)(0x80 | ((cp >> 6) & 0x3F));
            val += (char)(0x80 | (cp & 0x3F));
          }
          break;
        }
        default: return false;
      }
    } else {
      val += c;
    }
  }
  return false;  // unterminated string
}

std::atomic<bool> g_update_started{false};
std::mutex g_update_mu;
release_info g_update_pending;
bool g_update_pending_valid = false;

#if defined(_WIN32)
bool http_get(const std::string& url, std::string& out) {
  try {
    using namespace winrt::Windows::Web::Http;
    HttpClient http;
    HttpRequestMessage req(
        HttpMethod::Get(),
        winrt::Windows::Foundation::Uri(winrt::to_hstring(url)));
    // The GitHub API rejects requests without a User-Agent.
    req.Headers().Append(L"User-Agent", L"Tiramisu-Updater");
    req.Headers().Append(L"Accept", L"application/vnd.github+json");
    auto resp = http.SendRequestAsync(req).get();
    if (!resp.IsSuccessStatusCode()) return false;
    out = winrt::to_string(resp.Content().ReadAsStringAsync().get());
    return !out.empty();
  } catch (...) {
    return false;
  }
}

void log_update_line(const std::string& current, const std::string& latest,
                     update_decision d) {
  char msg[320];
  snprintf(msg, sizeof(msg), "update: current=%s latest=%s decision=%s",
           current.c_str(), latest.c_str(), update_decision_name(d));
  log_line(msg);
}
#endif  // _WIN32

}  // namespace

bool parse_version(const std::string& text, version_parts& out) {
  const size_t b = text.find_first_not_of(" \t\r\n");
  if (b == std::string::npos) return false;
  const size_t e = text.find_last_not_of(" \t\r\n");
  std::string s = strip_v_prefix(text.substr(b, e - b + 1));
  if (s.empty()) return false;
  version_parts v;
  int idx = 0;
  size_t pos = 0;
  while (true) {
    if (idx >= 4) return false;  // too many components
    const size_t dot = s.find('.', pos);
    const std::string comp =
        (dot == std::string::npos) ? s.substr(pos) : s.substr(pos, dot - pos);
    if (comp.empty() || comp.size() > 6) return false;
    int val = 0;
    for (const char c : comp) {
      if (c < '0' || c > '9') return false;
      val = val * 10 + (c - '0');
    }
    v.n[idx++] = val;
    if (dot == std::string::npos) break;
    pos = dot + 1;
  }
  out = v;
  return true;
}

int compare_versions(const version_parts& a, const version_parts& b) {
  for (int i = 0; i < 4; ++i) {
    if (a.n[i] != b.n[i]) return a.n[i] < b.n[i] ? -1 : 1;
  }
  return 0;
}

bool parse_release_feed(const std::string& json, release_info& out) {
  const size_t b = json.find_first_not_of(" \t\r\n");
  if (b == std::string::npos || json[b] != '{') return false;
  release_info r;
  if (!json_extract_string(json, "tag_name", r.tag)) return false;
  version_parts vp;
  if (!parse_version(r.tag, vp)) return false;
  r.version = strip_v_prefix(r.tag);
  if (!json_extract_string(json, "html_url", r.html_url)) return false;
  json_extract_string(json, "name", r.name);  // optional
  json_extract_string(json, "body", r.body);  // optional
  out = r;
  return true;
}

const char* update_decision_name(update_decision d) {
  switch (d) {
    case update_decision::show: return "show";
    case update_decision::current: return "current";
    case update_decision::disabled: return "disabled";
    case update_decision::error: return "error";
  }
  return "error";
}

update_decision decide_update(bool enabled, bool feed_ok,
                              const std::string& current_version,
                              const release_info& rel,
                              const std::string& seen_version,
                              std::string* latest_out) {
  if (latest_out) *latest_out = rel.version;
  if (!enabled) return update_decision::disabled;
  if (!feed_ok) return update_decision::error;
  version_parts cur, lat;
  if (!parse_version(current_version, cur) || !parse_version(rel.version, lat))
    return update_decision::error;
  if (compare_versions(lat, cur) <= 0) return update_decision::current;
  version_parts seen;
  if (parse_version(seen_version, seen) && compare_versions(lat, seen) == 0)
    return update_decision::current;  // already shown for this version
  return update_decision::show;
}

std::string update_notes_plain(const std::string& markdown, size_t max_chars) {
  std::string out;
  size_t pos = 0;
  const size_t n = markdown.size();
  bool first_line = true;
  while (pos <= n) {
    const size_t nl = markdown.find('\n', pos);
    std::string line = (nl == std::string::npos)
                           ? markdown.substr(pos)
                           : markdown.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    // Trim leading whitespace, then one heading / quote marker run.
    size_t i = 0;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
    if (i < line.size() && line[i] == '#') {
      while (i < line.size() && line[i] == '#') ++i;
      while (i < line.size() && line[i] == ' ') ++i;
    } else if (i < line.size() && line[i] == '>') {
      ++i;
      if (i < line.size() && line[i] == ' ') ++i;
    }
    line = line.substr(i);
    // Drop ** emphasis markers.
    std::string clean;
    clean.reserve(line.size());
    for (size_t k = 0; k < line.size(); ++k) {
      if (line[k] == '*' && k + 1 < line.size() && line[k + 1] == '*') {
        ++k;
        continue;
      }
      clean += line[k];
    }
    if (!first_line) out += '\n';
    first_line = false;
    out += clean;
    if (nl == std::string::npos) break;
    pos = nl + 1;
  }
  while (!out.empty() && (out.back() == '\n' || out.back() == ' ' ||
                          out.back() == '\t'))
    out.pop_back();
  if (out.size() > max_chars) {
    size_t cut = max_chars;
    const size_t nlpos = out.rfind('\n', cut);
    if (nlpos != std::string::npos && nlpos > max_chars / 2) cut = nlpos;
    out.resize(cut);
    while (!out.empty() && (out.back() == '\n' || out.back() == ' '))
      out.pop_back();
  }
  return out;
}

void update_check_start_async() {
  if (g_update_started.exchange(true)) return;
#if defined(_WIN32)
  std::thread([]() {
    try {
      winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (...) {
    }
    // Let the launcher finish booting before the check settles.
    std::this_thread::sleep_for(std::chrono::seconds(10));
    const host_settings s = settings_get_global();
    const std::string current = telemetry_app_version();
    if (!s.check_for_updates) {
      log_update_line(current, "", update_decision::disabled);
      return;
    }
    std::string feed;
    release_info rel;
    const bool fetched = http_get(s.update_feed_url, feed);
    const bool parsed = fetched && parse_release_feed(feed, rel);
    std::string latest;
    const update_decision d = decide_update(true, parsed, current, rel,
                                            s.update_seen_version, &latest);
    if (d == update_decision::show) {
      std::lock_guard<std::mutex> lk(g_update_mu);
      g_update_pending = rel;
      g_update_pending_valid = true;
    }
    log_update_line(current, latest, d);
  }).detach();
#endif
}

bool update_check_take_available(release_info& out) {
  std::lock_guard<std::mutex> lk(g_update_mu);
  if (!g_update_pending_valid) return false;
  out = g_update_pending;
  g_update_pending_valid = false;
  return true;
}

}  // namespace longan
