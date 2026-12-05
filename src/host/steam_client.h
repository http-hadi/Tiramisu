// tiramisu/src/host/steam_client.h
// Native Xbox UWP Steam Client:
//   * Steam QR account sign-in (BeginAuthSessionViaQR -> PollAuthSessionStatus)
//   * Persistent credentials & trt_steam_identity sync
//   * Steam WebAPI account profile, owned games (GetOwnedGames), and friends
//   * Native CM WebSocket + Protobuf + BCrypt AES-256/SHA-1 + CDN depot downloader
#ifndef TIRAMISU_HOST_STEAM_CLIENT_H
#define TIRAMISU_HOST_STEAM_CLIENT_H

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace longan {

inline constexpr char kSteamInstallPending[] = "\\.tiramisu\\steam-install-pending";
inline constexpr char kSteamLaunchExe[] = "\\.tiramisu\\steam-launch-exe.txt";

struct steam_library_item {
  uint32_t app_id = 0;
  std::string title;
  uint64_t size_bytes = 0;
  std::string size_str;
  bool installed = false;
  bool downloading = false;
  bool queued = false;
  float download_pct = 0.0f;
  std::string status_text;
  std::string install_dir;
  std::string main_exe;
};

struct steam_account_snapshot {
  bool signed_in = false;
  uint64_t steamid64 = 0;
  std::string account_name;
  std::string persona;
  std::string status_line;
  std::string qr_url;
  bool busy = false;
};

struct steam_social_friend {
  uint64_t id = 0;
  std::string name;
  int state = 0;
  std::string game;
};

struct steam_social_notification {
  uint64_t id = 0;
  uint64_t friend_id = 0;
  std::string text;
};

struct steam_social_snapshot {
  std::string status;
  bool friends_loaded = false;
  bool needs_relink = false;
  std::vector<steam_social_friend> friends;
  std::vector<steam_social_notification> notifications;
};

// Start or reconnect the linked account's social session when due.
void steam_client_tick_social();
steam_social_snapshot steam_client_social();

// Initialize Steam client state from persisted token/identity + local library.
void steam_client_init(const std::string& state_dir, const std::string& games_dir);

// Sign out and wipe cached credentials/identity.
void steam_client_sign_out();

// Request QR login via Steam IAuthenticationService. Runs asynchronously.
void steam_client_begin_qr(std::function<void()> on_library_updated = nullptr);

// Refresh owned games + friends from Steam WebAPI asynchronously (when signed in).
void steam_client_refresh_remote(std::function<void()> on_library_updated = nullptr);

// Re-scan local games_dir against known Steam items.
void steam_client_rescan_local();

// Download and install an owned Steam game natively onto the console.
// Fails visibly with status_text if signed out, unowned, or unsupported codec.
bool steam_client_download_app(uint32_t app_id,
                               std::function<void()> on_complete = nullptr);
bool steam_client_cancel_download(uint32_t app_id);

struct steam_store_item {
  uint32_t app_id = 0;
  std::string title;
  std::string price_str;
  bool windows = true;
  std::string controller_support;
  bool owned = false;
  bool installed = false;
  bool downloading = false;
  bool queued = false;
  float download_pct = 0.0f;
  std::string status_text;
  bool discounted = false;
  int discount_percent = 0;
  std::string original_price_str;
  std::string short_description;
  std::string genres;
};

// Snapshot current account + library items for UI/main loop (thread-safe).
steam_account_snapshot steam_client_account();
// The render loop can keep its last snapshot when a Steam worker owns the lock.
bool steam_client_try_dashboard_snapshot(steam_account_snapshot* account,
                                         steam_social_snapshot* social,
                                         uint64_t* library_revision,
                                         std::vector<steam_library_item>* changed_library);
std::vector<steam_library_item> steam_client_items();

// Public Steam Store catalog search (no account required). Matches are tagged
// with local ownership/install/download status from the current library.
bool steam_client_search_store(const std::string& query,
                               std::vector<steam_store_item>* out,
                               std::string* err = nullptr);

// Public Steam Store featured categories (kind: 0=top_sellers, 1=specials,
// 2=new_releases). Fetches once and caches all three categories for 10 minutes.
bool steam_client_store_featured(int kind, std::vector<steam_store_item>& out,
                                 std::string& err);

// Public Steam Store single appdetails lookup (cached per appid).
bool steam_client_app_details(uint32_t app_id, steam_store_item& out,
                              std::string& err);

} // namespace longan

#endif // TIRAMISU_HOST_STEAM_CLIENT_H
