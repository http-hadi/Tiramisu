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
#include <cstdint>
#include <string>
#include <vector>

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

// One downloadable file attached to a GitHub release (an .msix package
// or its signing certificate).
struct release_asset {
  std::string name;  // e.g. "Tiramisu.msix"
  std::string url;   // browser_download_url
  uint64_t size = 0;
};

// The fields of a GitHub "latest release" response the notification needs.
struct release_info {
  std::string tag;       // raw tag_name, e.g. "v0.2.27.0"
  std::string version;   // tag with the leading v stripped, e.g. "0.2.27.0"
  std::string name;      // release title (may be empty)
  std::string html_url;  // release page URL (the QR target)
  std::string body;      // release notes, markdown source
  std::vector<release_asset> assets;  // release attachments (may be empty)
};

// Extracts tag / name / html_url / body from a GitHub releases JSON body.
// Returns false (leaving `out` untouched) when the body is not a JSON
// object carrying a parseable tag_name and an html_url.
bool parse_release_feed(const std::string& json, release_info& out);

// Extracts the assets array of a GitHub release payload. Returns false
// when the payload carries no assets array; individual entries lacking a
// name or a download URL are skipped.
bool parse_release_assets(const std::string& json,
                          std::vector<release_asset>& out);

// Picks the install package + certificate assets for one edition of the
// app from a parsed release. The main edition ships "Tiramisu.msix" +
// "dev.cer"; the Edge-spoof edition ships "Tiramisu-EdgeSpoof.msix" +
// "edge-dev.cer". Matching is case-insensitive, with a suffix fallback
// that still keeps the two editions apart. Returns true when a package
// asset was found (the cert is optional and may come back empty).
bool select_update_assets(const release_info& rel, bool edge_edition,
                          release_asset& package_out, release_asset& cert_out);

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

// The newest release the background check has seen this run, whether or
// not the popup was shown for it. False when no check has settled yet.
bool update_check_latest_release(release_info& out);

// The running build's version string ("" off-Windows).
std::string update_current_version();

// ---- On-console update download --------------------------------------
// The popup's "Download on this console" path: the app fetches the new
// release's package (+ cert) itself into LocalState\update\<version>\,
// and the LAN web server (webxfer) serves those files back out at
// /update so the user can pull them onto a phone and install them
// through the Device Portal. An Xbox app cannot install a package
// itself; this removes every other step of the manual flow.

enum class update_download_state { idle, downloading, ready, error };

struct update_download_status {
  update_download_state state = update_download_state::idle;
  uint64_t done = 0;    // bytes fetched so far (package first, then cert)
  uint64_t total = 0;   // bytes expected (0 when unknown)
  std::string version;  // release version being fetched / ready
  std::string error;    // short failure note when state == error
};

// Records which edition is running (Edge-spoof package identity) so the
// downloader and the web routes pick the matching release assets.
void update_set_edge_edition(bool edge);

// Sets the download root (<local_state>\update) and adopts any package
// a previous run already downloaded, so /update keeps working across
// relaunches. Call once at boot.
void update_download_init(const std::string& local_state);

// Starts fetching the given release's package + cert in the background.
// Returns false when a download is already running, the download root
// was never set, or the release has no package asset for this edition.
bool update_download_start(const release_info& rel);

update_download_status update_download_get_status();

// Paths of the downloaded files (empty unless the state is ready; the
// cert path stays empty when the release carried no cert asset).
std::string update_download_package_path();
std::string update_download_cert_path();
std::string update_download_package_name();

}  // namespace longan

#endif
