// tiramisu/src/host/update_check.h
// In-app "new version available" check: once per launch the host asks the
// GitHub releases feed for the latest Tiramisu release and, when it is
// strictly newer than the running build and has not been shown before,
// surfaces a one-time modal in the launcher (see ui.cpp's update modal).
//
// The version / JSON / decision core is pure std::string work so the
// offline gate can exercise it on Linux; only the fetch itself is WinRT
// and lives behind _WIN32 in update_check.cpp (mirrors telemetry.cpp).
#ifndef TIRAMISU_UPDATE_CHECK_H
#define TIRAMISU_UPDATE_CHECK_H

#include <cstddef>
#include <string>

namespace longan {

// A dotted version: "v0.2.27.0", "0.2.27", "1" ... Missing trailing
// components count as 0.
struct version_parts {
  int n[4] = {0, 0, 0, 0};
};

// Parses an optional leading 'v'/'V', then 1-4 dot-separated non-negative
// integers (surrounding whitespace is trimmed). Returns false on anything
// else: empty, letters, negatives, empty or extra components.
bool parse_version(const std::string& text, version_parts& out);

// -1 / 0 / +1 lexicographic compare over the 4 components.
int compare_versions(const version_parts& a, const version_parts& b);

// The fields of a GitHub "latest release" response the notification needs.
struct release_info {
  std::string tag;       // raw tag_name, e.g. "v0.2.27.0"
  std::string version;   // tag with the leading v stripped, e.g. "0.2.27.0"
  std::string name;      // release title (may be empty)
  std::string html_url;  // release page URL (the QR target)
  std::string body;      // release notes, markdown source
};

// Extracts tag / name / html_url / body from a GitHub releases JSON body.
// Returns false (leaving `out` untouched) when the body is not a JSON
// object carrying a parseable tag_name and an html_url.
bool parse_release_feed(const std::string& json, release_info& out);

enum class update_decision { show, current, disabled, error };
const char* update_decision_name(update_decision d);

// The one place the show rule lives (the background worker and the tests
// both call this): the popup shows only when the check is enabled, the
// feed parsed, the feed version is strictly newer than the running one,
// and that version was not already shown. Fills latest_out (when given)
// with the feed version string, for the log line, whenever it is known.
update_decision decide_update(bool enabled, bool feed_ok,
                              const std::string& current_version,
                              const release_info& rel,
                              const std::string& seen_version,
                              std::string* latest_out = nullptr);

// Release-notes markdown -> the plain text the modal draws: heading and
// quote markers stripped, ** emphasis removed, lines kept, result
// truncated to at most max_chars (on a line boundary when one is near).
std::string update_notes_plain(const std::string& markdown, size_t max_chars);

// Starts the once-per-launch background check (a second call is a no-op).
// Honors the check_for_updates setting and logs exactly one
// "update: current=<v> latest=<v> decision=<show|current|disabled|error>"
// line when the check settles.
void update_check_start_async();

// When the worker decided "show", hands the release to the caller exactly
// once (later calls return false). Polled from the launcher loop.
bool update_check_take_available(release_info& out);

}  // namespace longan

#endif
