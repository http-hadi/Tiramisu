// tiramisu/src/host/steam_client.cpp
// Native Xbox UWP Steam Client + CM/CDN Depot Downloader.
#include "steam_client.h"
#include "steam_protocol.h"
#include "steam_install.h"
#include "steam_download_http.h"
#include "host_log.h"
#include "../trt/bridge_steam.h"
#include "../trt/steam_auth.h"
#include "../trt/steam_library.h"
#include "../trt/engine_synthesizer.h"
#include "../trt/pc2xb_translator.h"
#include "vendor/miniz.h"
#include "../../third_party/zstd.h"

#include <windows.h>
#include <bcrypt.h>

#include <winrt/base.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/windows.networking.sockets.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Web.Http.h>
#include <winrt/windows.web.http.headers.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <limits>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>

namespace longan {

namespace {

std::mutex g_mu;
std::string g_state_dir;
std::string g_games_dir;
steam_account_snapshot g_acct;
std::string g_refresh_token;
std::string g_access_token;
std::vector<steam_library_item> g_items;
uint64_t g_library_revision = 0;  // guarded by g_mu
uint64_t g_install_revision = 0;  // guarded by g_mu
std::atomic<bool> g_local_scan_running{false}, g_local_scan_requested{false};
uint64_t g_account_generation = 0;  // guarded by g_mu
struct steam_download_job {
  uint32_t app_id;
  uint64_t steamid;
  std::function<void()> complete;
};
std::deque<steam_download_job> g_download_queue;
uint32_t g_active_download = 0;  // guarded by g_mu
uint64_t g_active_download_account = 0;
bool g_cancel_download = false;
bool g_install_committed = false;
constexpr size_t k_max_queued_downloads = 32;

// ---- UTF helpers ----
std::wstring u8to16(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
  if (n <= 0) return std::wstring(s.begin(), s.end());
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
  return w;
}

std::string u16to8(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0,
                              nullptr, nullptr);
  if (n <= 0) {
    std::string out;
    for (wchar_t c : w) out.push_back((c >= 0x20 && c < 0x7F) ? (char)c : '?');
    return out;
  }
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr,
                      nullptr);
  return s;
}

std::string sanitize_dirname(const std::string& s) {
  std::string out;
  for (unsigned char c : s) {
    if (std::isalnum(c) || c == ' ' || c == '-' || c == '_' || c == '.') {
      out.push_back((char)c);
    }
  }
  while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
  return out.empty() ? "SteamApp" : out;
}

std::string format_bytes(uint64_t b) {
  char buf[64];
  if (b >= (1ULL << 30)) {
    snprintf(buf, sizeof(buf), "%.1f GB", (double)b / (double)(1ULL << 30));
  } else if (b >= (1ULL << 20)) {
    snprintf(buf, sizeof(buf), "%.1f MB", (double)b / (double)(1ULL << 20));
  } else if (b >= 1024) {
    snprintf(buf, sizeof(buf), "%.0f KB", (double)b / 1024.0);
  } else if (b > 0) {
    snprintf(buf, sizeof(buf), "%llu B", (unsigned long long)b);
  } else {
    return "Steam";
  }
  return buf;
}

void ensure_dir_recursive(const std::string& path) {
  std::string cur;
  for (size_t i = 0; i < path.size(); ++i) {
    char c = path[i];
    cur.push_back(c);
    if ((c == '\\' || c == '/') && cur.size() > 3) {
      CreateDirectoryA(cur.c_str(), nullptr);
    }
  }
  if (!cur.empty()) CreateDirectoryA(cur.c_str(), nullptr);
}

void ensure_winrt_mta() {
  try {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
  } catch (...) {
  }
}

uint64_t extract_steamid_from_jwt(const std::string& jwt) {
  return steam_extract_steamid_from_jwt(jwt);
}

// ---- Token file persistence ----
std::string token_file_path(const std::string& state_dir) {
  return state_dir + "\\steam.token";
}

void save_credentials(const std::string& state_dir, uint64_t steamid64,
                      const std::string& acct_name, const std::string& persona,
                      const std::string& refresh_tok,
                      const std::string& access_tok) {
  winrt::Windows::Data::Json::JsonObject obj;
  obj.Insert(L"steamid64", winrt::Windows::Data::Json::JsonValue::CreateStringValue(
                               u8to16(std::to_string(steamid64))));
  obj.Insert(L"account_name", winrt::Windows::Data::Json::JsonValue::CreateStringValue(
                                  u8to16(acct_name)));
  obj.Insert(L"persona", winrt::Windows::Data::Json::JsonValue::CreateStringValue(
                             u8to16(persona.empty() ? acct_name : persona)));
  obj.Insert(L"refresh_token", winrt::Windows::Data::Json::JsonValue::CreateStringValue(
                                   u8to16(refresh_tok)));
  obj.Insert(L"access_token", winrt::Windows::Data::Json::JsonValue::CreateStringValue(
                                  u8to16(access_tok)));
  std::string json_u8 = u16to8(std::wstring(obj.Stringify().c_str()));
  const std::string final_path = token_file_path(state_dir);
  const std::string tmp_path = final_path + ".tmp";
  FILE* fp = fopen(tmp_path.c_str(), "wb");
  if (fp) {
    const size_t written = fwrite(json_u8.data(), 1, json_u8.size(), fp);
    fflush(fp);
    fclose(fp);
    if (written == json_u8.size()) {
      MoveFileExA(tmp_path.c_str(), final_path.c_str(),
                  MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    } else {
      DeleteFileA(tmp_path.c_str());
    }
  }
  trt_steam_identity id;
  id.steamid64 = std::to_string(steamid64);
  id.persona = persona.empty() ? acct_name : persona;
  id.method = "steam_qr";
  id.signed_in = (steamid64 != 0);
  trt_steam_auth_save(state_dir, id);
  if (id.signed_in) {
    trt_steam_set_identity(id.steamid64.c_str(), id.persona.c_str());
  }
}

// ---- WinRT HTTP helpers ----
std::wstring uri_escape(const std::wstring& s) {
  try {
    return std::wstring(
        winrt::Windows::Foundation::Uri::EscapeComponent(s).c_str());
  } catch (...) {
    return s;
  }
}

bool http_get_text(const std::string& url, std::string* out, std::string* err) {
  try {
    using namespace winrt::Windows::Web::Http;
    HttpClient http;
    auto resp = http.GetAsync(winrt::Windows::Foundation::Uri(u8to16(url))).get();
    if (!resp.IsSuccessStatusCode()) {
      if (err) {
        char b[64];
        snprintf(b, sizeof(b), "HTTP %d", (int)resp.StatusCode());
        *err = b;
      }
      return false;
    }
    *out = u16to8(std::wstring(resp.Content().ReadAsStringAsync().get().c_str()));
    return true;
  } catch (winrt::hresult_error const& e) {
    if (err) *err = u16to8(std::wstring(e.message().c_str()));
    return false;
  } catch (...) {
    if (err) *err = "HTTP GET failed";
    return false;
  }
}

bool http_post_protobuf_steam(const std::string& endpoint,
                              const std::vector<uint8_t>& pb_in,
                              std::vector<uint8_t>* pb_out,
                              std::string* err,
                              int32_t* out_eresult = nullptr) {
  if (out_eresult) *out_eresult = 1;
  try {
    using namespace winrt::Windows::Web::Http;
    using namespace winrt::Windows::Storage::Streams;
    HttpClient http;
    const std::string url =
        endpoint.find('?') == std::string::npos
            ? (endpoint + "?format=protobuf_raw")
            : (endpoint + "&format=protobuf_raw");
    const std::string b64 = steam_b64_encode(pb_in.data(), pb_in.size());
    const std::wstring body = L"input_protobuf_encoded=" + uri_escape(u8to16(b64));
    HttpStringContent content(body, UnicodeEncoding::Utf8,
                              L"application/x-www-form-urlencoded");
    auto resp =
        http.PostAsync(winrt::Windows::Foundation::Uri(u8to16(url)), content)
            .get();
    if (out_eresult) {
      auto hdrs = resp.Headers();
      if (hdrs.HasKey(L"X-eresult")) {
        *out_eresult = _wtoi(hdrs.Lookup(L"X-eresult").c_str());
      }
    }
    if (!resp.IsSuccessStatusCode()) {
      if (err) {
        char b[64];
        snprintf(b, sizeof(b), "HTTP %d", (int)resp.StatusCode());
        *err = b;
      }
      return false;
    }
    IBuffer buf = resp.Content().ReadAsBufferAsync().get();
    DataReader dr = DataReader::FromBuffer(buf);
    pb_out->resize(buf.Length());
    if (!pb_out->empty()) dr.ReadBytes(*pb_out);
    return true;
  } catch (winrt::hresult_error const& e) {
    if (err) *err = u16to8(std::wstring(e.message().c_str()));
    return false;
  } catch (...) {
    if (err) *err = "HTTP POST protobuf failed";
    return false;
  }
}

[[maybe_unused]] bool http_post_form_steam(const std::string& endpoint,
                          const std::string& input_json, std::string* out,
                          std::string* err) {
  try {
    using namespace winrt::Windows::Web::Http;
    HttpClient http;
    const std::wstring body =
        L"input_protobuf_encoded=false&input=" + uri_escape(u8to16(input_json));
    HttpStringContent content(
        body, winrt::Windows::Storage::Streams::UnicodeEncoding::Utf8,
        L"application/x-www-form-urlencoded");
    auto resp =
        http.PostAsync(winrt::Windows::Foundation::Uri(u8to16(endpoint)), content)
            .get();
    if (!resp.IsSuccessStatusCode()) {
      if (err) {
        char b[64];
        snprintf(b, sizeof(b), "HTTP %d", (int)resp.StatusCode());
        *err = b;
      }
      return false;
    }
    *out = u16to8(std::wstring(resp.Content().ReadAsStringAsync().get().c_str()));
    return true;
  } catch (winrt::hresult_error const& e) {
    if (err) *err = u16to8(std::wstring(e.message().c_str()));
    return false;
  } catch (...) {
    if (err) *err = "HTTP POST failed";
    return false;
  }
}

// pb_writer & pb_reader live in steam_protocol.h

// ---- BCrypt AES-256 ----
bool bcrypt_aes256_decrypt_steam(const uint8_t* cipher, size_t cipher_len,
                                 const uint8_t key[32],
                                 std::vector<uint8_t>* plain) {
  if (cipher_len < 32 || (cipher_len % 16) != 0) return false;
  BCRYPT_ALG_HANDLE hEcb = nullptr;
  BCRYPT_ALG_HANDLE hCbc = nullptr;
  BCRYPT_KEY_HANDLE kEcb = nullptr;
  BCRYPT_KEY_HANDLE kCbc = nullptr;
  if (BCryptOpenAlgorithmProvider(&hEcb, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0)
    return false;
  if (BCryptOpenAlgorithmProvider(&hCbc, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0) {
    BCryptCloseAlgorithmProvider(hEcb, 0);
    return false;
  }
  bool ok = false;
  BCryptSetProperty(hEcb, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_ECB,
                    sizeof(BCRYPT_CHAIN_MODE_ECB), 0);
  BCryptSetProperty(hCbc, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_CBC,
                    sizeof(BCRYPT_CHAIN_MODE_CBC), 0);
  if (BCryptGenerateSymmetricKey(hEcb, &kEcb, nullptr, 0, (PUCHAR)key, 32, 0) >=
          0 &&
      BCryptGenerateSymmetricKey(hCbc, &kCbc, nullptr, 0, (PUCHAR)key, 32, 0) >=
          0) {
    uint8_t iv[16] = {};
    ULONG cbOut = 0;
    if (BCryptDecrypt(kEcb, (PUCHAR)cipher, 16, nullptr, nullptr, 0, iv, 16,
                      &cbOut, 0) >= 0 &&
        cbOut == 16) {
      const uint8_t* body = cipher + 16;
      const ULONG body_len = (ULONG)(cipher_len - 16);
      plain->resize(body_len);
      if (BCryptDecrypt(kCbc, (PUCHAR)body, body_len, nullptr, iv, 16,
                        plain->data(), body_len, &cbOut,
                        BCRYPT_BLOCK_PADDING) >= 0) {
        plain->resize(cbOut);
        ok = true;
      }
    }
  }
  if (kEcb) BCryptDestroyKey(kEcb);
  if (kCbc) BCryptDestroyKey(kCbc);
  BCryptCloseAlgorithmProvider(hEcb, 0);
  BCryptCloseAlgorithmProvider(hCbc, 0);
  return ok;
}

// ---- Compression helpers (gzip raw, PK zip, compact LZMA1 for VZ) ----
bool gzip_decompress(const uint8_t* in, size_t in_len,
                     std::vector<uint8_t>* out) {
  if (in_len < 18 || in[0] != 0x1F || in[1] != 0x8B) return false;
  size_t off = 10;
  uint8_t flg = in[3];
  if (flg & 0x04) {
    if (off + 2 > in_len) return false;
    uint16_t xlen = (uint16_t)in[off] | ((uint16_t)in[off + 1] << 8);
    off += 2 + xlen;
  }
  if (flg & 0x08) {
    while (off < in_len && in[off] != 0) ++off;
    ++off;
  }
  if (flg & 0x10) {
    while (off < in_len && in[off] != 0) ++off;
    ++off;
  }
  if (flg & 0x02) off += 2;
  if (off + 8 >= in_len) return false;
  size_t raw_len = in_len - off - 8;
  mz_stream s{};
  if (mz_inflateInit2(&s, -MZ_DEFAULT_WINDOW_BITS) != MZ_OK) return false;
  s.next_in = in + off;
  s.avail_in = (unsigned int)raw_len;
  out->clear();
  uint8_t tmp[16384];
  int rc = MZ_OK;
  do {
    s.next_out = tmp;
    s.avail_out = sizeof(tmp);
    rc = mz_inflate(&s, MZ_NO_FLUSH);
    if (rc != MZ_OK && rc != MZ_STREAM_END) {
      mz_inflateEnd(&s);
      return false;
    }
    size_t got = sizeof(tmp) - s.avail_out;
    out->insert(out->end(), tmp, tmp + got);
  } while (rc != MZ_STREAM_END);
  mz_inflateEnd(&s);
  return true;
}

// adler32_steam & lzma1_decode_raw live in steam_protocol.h

bool decompress_steam_payload(const uint8_t* raw, size_t len,
                              uint32_t expected_size,
                              std::vector<uint8_t>* out, std::string* err) {
  if (len >= 23 && raw[0] == 'V' && raw[1] == 'S' && raw[2] == 'Z' &&
      raw[3] == 'a') {
    // Valve VZstd container (SteamKit VZstdUtil):
    //   header: "VSZa" + CRC32 (4 bytes)
    //   body:   standard zstd frame
    //   footer: CRC32 (4), decompressed size (4), 4 unknown bytes, "zsv" (3)
    // The body is NOT just the bytes after the magic; the header CRC and the
    // 15-byte footer must be stripped before calling zstd.
    if (raw[len - 3] != 'z' || raw[len - 2] != 's' || raw[len - 1] != 'v') {
      if (err) *err = "VSZa footer missing zsv";
      return false;
    }
    const uint32_t footer_size =
        (uint32_t)raw[len - 11] | ((uint32_t)raw[len - 10] << 8) |
        ((uint32_t)raw[len - 9] << 16) | ((uint32_t)raw[len - 8] << 24);
    if (expected_size != 0 && footer_size != expected_size) {
      if (err) *err = "VSZa size " + std::to_string(footer_size) +
                      " does not match manifest " +
                      std::to_string(expected_size);
      return false;
    }

    unsigned long long need = expected_size ? expected_size : footer_size;
    const uint8_t* frame = raw + 8;
    const size_t frame_len = len - 8 - 15;
    if (need == 0) {
      need = ZSTD_getFrameContentSize(frame, frame_len);
      if (need == ZSTD_CONTENTSIZE_ERROR || need == ZSTD_CONTENTSIZE_UNKNOWN) {
        if (err) *err = "VSZa frame size unknown";
        return false;
      }
    }
    if (need > (unsigned long long)64 * 1024 * 1024) {
      if (err) *err = "VSZa frame too large";
      return false;
    }
    out->resize((size_t)need);
    size_t written = ZSTD_decompress(out->data(), out->size(), frame, frame_len);
    if (ZSTD_isError(written)) {
      if (err) *err = std::string("VSZa zstd error: ") +
                      ZSTD_getErrorName(written);
      out->clear();
      return false;
    }
    if (footer_size != 0 && written != footer_size) {
      if (err) *err = "VSZa decompressed to " + std::to_string(written) +
                      ", footer says " + std::to_string(footer_size);
      out->clear();
      return false;
    }
    out->resize(written);
    return true;
  }
  if (len >= 2 && raw[0] == 'P' && raw[1] == 'K') {
    mz_zip_archive za{};
    if (!mz_zip_reader_init_mem(&za, raw, len, 0)) {
      if (err) *err = "zip reader init failed";
      return false;
    }
    bool ok = false;
    if (mz_zip_reader_get_num_files(&za) > 0) {
      size_t sz = 0;
      void* p = mz_zip_reader_extract_to_heap(&za, 0, &sz, 0);
      if (p) {
        out->assign((const uint8_t*)p, (const uint8_t*)p + sz);
        mz_free(p);
        ok = true;
      }
    }
    mz_zip_reader_end(&za);
    if (!ok && err) *err = "zip extract failed";
    return ok;
  }
  if (len >= 22 && raw[0] == 'V' && raw[1] == 'Z' && raw[2] == 'a' &&
      raw[len - 2] == 'z' && raw[len - 1] == 'v') {
    // Valve VZ: 'V','Z','a',timestamp/crc(4),props(5),data...,
    // crc32(4),size(4),'z','v'. The decompressed size is the four bytes at
    // len-6, not the last four bytes (those are size high bytes + 'z','v').
    uint32_t sz = (uint32_t)raw[len - 6] | ((uint32_t)raw[len - 5] << 8) |
                  ((uint32_t)raw[len - 4] << 16) |
                  ((uint32_t)raw[len - 3] << 24);
    if (sz == 0) sz = expected_size;
    if (expected_size > 0 && sz != expected_size) {
      if (err) *err = "VZ size " + std::to_string(sz) +
                      " does not match manifest " +
                      std::to_string(expected_size);
      return false;
    }
    // Header is 12 bytes (7-byte VZ prefix + 5 LZMA props); footer is 10.
    if (!lzma1_decode_raw(raw + 7, raw + 12, len - 22, sz, out)) {
      if (err) *err = "VZ LZMA1 decode failed";
      return false;
    }
    return true;
  }
  if (expected_size > 0 && len == expected_size) {
    out->assign(raw, raw + len);
    return true;
  }
  if (err) *err = "unknown Steam compression signature";
  return false;
}

// The WinRT MessageWebSocket callbacks capture `this`. A stack-allocated
// session died before the Closed/MessageReceived delegates did on the console
// (HoloCure 2420510: FAIL then HOST UNHANDLED 0xC0000005). Keep the session
// shared and have callbacks hold a strong reference so the delegate cannot
// outlive the object it touches.
class cm_session : public std::enable_shared_from_this<cm_session> {
 public:
  winrt::Windows::Networking::Sockets::MessageWebSocket ws{nullptr};
  std::mutex rx_mu;
  std::condition_variable rx_cv;
  std::deque<std::vector<uint8_t>> rx_msgs;
  size_t rx_bytes = 0;
  bool closed = false;
  std::function<void(const cm_packet_view&)> on_packet;
  bool server_unavailable = false;
  int heartbeat_seconds = 20;
  int32_t session_id = 0;
  uint64_t steamid = 0;
  uint64_t job_seq = 1;
  int32_t last_eresult = 2;
  bool last_has_eresult = false;

  ~cm_session() {
    if (ws) {
      try {
        ws.Close(1000, L"done");
      } catch (...) {
      }
    }
  }

  bool connect(const std::string& host, std::string* err) {
    try {
      using namespace winrt::Windows::Networking::Sockets;
      ws = MessageWebSocket();
      ws.Control().MessageType(SocketMessageType::Binary);
      const auto weak = weak_from_this();
      ws.MessageReceived([weak](MessageWebSocket const&,
                                MessageWebSocketMessageReceivedEventArgs const& a) {
        const auto self = weak.lock();
        if (!self) return;
        try {
          auto dr = a.GetDataReader();
          uint32_t n = dr.UnconsumedBufferLength();
          if (n > 16u * 1024 * 1024) return;
          std::vector<uint8_t> pkt(n);
          if (n > 0) dr.ReadBytes(pkt);
          std::lock_guard<std::mutex> lk(self->rx_mu);
          if (self->rx_msgs.size() >= 256 || self->rx_bytes + n > 16u * 1024 * 1024) {
            self->closed = true;
            self->rx_cv.notify_all();
            return;
          }
          self->rx_bytes += n;
          self->rx_msgs.push_back(std::move(pkt));
          self->rx_cv.notify_all();
        } catch (...) {
        }
      });
      ws.Closed([weak](auto const&, auto const&) {
        const auto self = weak.lock();
        if (!self) return;
        std::lock_guard<std::mutex> lk(self->rx_mu);
        self->closed = true;
        self->rx_cv.notify_all();
      });
      std::string url = "wss://" + host + "/cmsocket/";
      ws.ConnectAsync(winrt::Windows::Foundation::Uri(u8to16(url))).get();
      return true;
    } catch (winrt::hresult_error const& e) {
      if (err) *err = u16to8(std::wstring(e.message().c_str()));
      return false;
    } catch (...) {
      if (err) *err = "CM WebSocket connect failed";
      return false;
    }
  }

  bool send_proto(uint32_t emsg, const pb_writer& header_fields,
                  const pb_writer& body, uint64_t job_id = 0,
                  const std::string& target_job_name = std::string()) {
    try {
      std::vector<uint8_t> pkt = cm_build_proto_packet(
          emsg, steamid, session_id, job_id, target_job_name, header_fields, body);
      auto dw = winrt::Windows::Storage::Streams::DataWriter(ws.OutputStream());
      dw.WriteBytes(pkt);
      dw.StoreAsync().get();
      dw.DetachStream();
      return true;
    } catch (...) {
      return false;
    }
  }

  // Wait for a specific EMsg (automatically unpacks EMsgMulti = 1)
  bool recv_emsg(uint32_t want_emsg, std::vector<uint8_t>* out_body,
                 int timeout_ms = 12000, uint64_t want_job = 0) {
    auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (true) {
      if (std::chrono::steady_clock::now() >= deadline) return false;
      std::vector<uint8_t> pkt;
      {
        std::unique_lock<std::mutex> lk(rx_mu);
        if (rx_msgs.empty()) {
          if (closed || server_unavailable) return false;
          if (rx_cv.wait_until(lk, deadline) == std::cv_status::timeout) {
            return false;
          }
          if (rx_msgs.empty()) {
            if (closed || server_unavailable) return false;
            continue;
          }
        }
        pkt = std::move(rx_msgs.front());
        rx_bytes -= pkt.size();
        rx_msgs.pop_front();
      }
      if (dispatch_pkt(pkt, want_emsg, out_body, want_job)) return true;
      if (server_unavailable) return false;
    }
  }

  bool disconnected() {
    std::lock_guard<std::mutex> lock(rx_mu);
    return closed || server_unavailable;
  }

  // Steam's modern service RPCs (e.g. ContentServerDirectory) are sent as
  // EMsg.ServiceMethodCallFromClient (151) with target_job_name in the header
  // and answered with EMsg.ServiceMethodResponse (147), whose body is the raw
  // serialized service response directly.
  bool unified_call(const std::string& method, const pb_writer& request,
                    std::vector<uint8_t>* response, std::string* err) {
    last_eresult = 2;
    last_has_eresult = false;
    const uint64_t job = job_seq++;
    if (!send_proto(151 /* ServiceMethodCallFromClient */, {}, request, job,
                    method)) {
      if (err) *err = "service request send failed";
      return false;
    }
    std::vector<uint8_t> pkt_body;
    if (!recv_emsg(147 /* ServiceMethodResponse */, &pkt_body, 12000, job)) {
      if (err) {
        if (last_has_eresult && last_eresult != 1)
          *err = "service error (eresult=" + std::to_string(last_eresult) + ")";
        else if (server_unavailable)
          *err = "Steam CM unavailable";
        else
          *err = "service response timeout";
      }
      return false;
    }
    return cm_unwrap_service_response(pkt_body.data(), pkt_body.size(), false,
                                      last_eresult, last_has_eresult, response,
                                      err);
  }

  bool dispatch_pkt(const std::vector<uint8_t>& pkt, uint32_t want_emsg,
                    std::vector<uint8_t>* out_body, uint64_t want_job = 0) {
    cm_packet_view view;
    if (!cm_parse_packet_header(pkt.data(), pkt.size(), &view)) return false;
    if (!view.is_proto) {
      if (view.emsg == 5500 /* ClientServerUnavailable */) {
        server_unavailable = true;
      }
      return false;
    }
    if (view.steamid != 0) steamid = view.steamid;
    if (view.has_session_id && view.session_id != 0) session_id = view.session_id;
    if (view.has_eresult) {
      last_eresult = view.eresult;
      last_has_eresult = true;
    }

    if (view.emsg == 1 /* EMsgMulti */) {
      pb_reader mr{view.body, view.body_len};
      uint32_t f = 0, wt = 0;
      uint32_t uncomp_sz = 0;
      const uint8_t* payload = nullptr;
      size_t payload_len = 0;
      while (mr.next(&f, &wt)) {
        if (f == 1 && wt == 0) {
          uint64_t u = 0;
          mr.read_varint(&u);
          uncomp_sz = (uint32_t)u;
        } else if (f == 2 && wt == 2) {
          mr.read_bytes(&payload, &payload_len);
        } else {
          if (!mr.skip(wt)) break;
        }
      }
      std::vector<uint8_t> flat;
      if (uncomp_sz > 0 && payload) {
        if (!gzip_decompress(payload, payload_len, &flat)) return false;
      } else if (payload) {
        flat.assign(payload, payload + payload_len);
      }
      size_t off = 0;
      while (off + 4 <= flat.size()) {
        uint32_t sub_len = 0;
        std::memcpy(&sub_len, flat.data() + off, 4);
        off += 4;
        if (sub_len > flat.size() - off) break;
        std::vector<uint8_t> sub(flat.begin() + off, flat.begin() + off + sub_len);
        off += sub_len;
        if (dispatch_pkt(sub, want_emsg, out_body, want_job)) return true;
      }
      return false;
    }
    if (on_packet) on_packet(view);
    if (want_emsg != 0 && view.emsg == want_emsg) {
      if (want_job != 0 && view.jobid_target != 0 && view.jobid_target != want_job)
        return false;
      out_body->assign(view.body, view.body + view.body_len);
      return true;
    }
    return false;
  }
};

#include "steam_social.inl"

struct depot_download_t {
  uint32_t id = 0;
  std::array<uint8_t, 32> key{};
  std::vector<std::string> tokens;
  std::vector<depot_file_t> files;
};

bool parse_manifest_blob(const std::vector<uint8_t>& blob,
                         const uint8_t depot_key[32],
                         std::vector<depot_file_t>* files, std::string* err) {
  auto unzip = [](const uint8_t* raw, size_t len, std::vector<uint8_t>* out,
                  std::string* uerr) -> bool {
    return decompress_steam_payload(raw, len, 0, out, uerr);
  };
  auto dec = [](const uint8_t* cipher, size_t len, const uint8_t key[32],
                std::vector<uint8_t>* plain) -> bool {
    return bcrypt_aes256_decrypt_steam(cipher, len, key, plain);
  };
  return parse_manifest_blob_core(blob, depot_key, dec, unzip, files, err);
}

struct local_steam_entry {
  std::string dir;
  steam_local_install install;
};
using local_steam_index = std::unordered_map<uint32_t, local_steam_entry>;

local_steam_index read_local_steam_installs(const std::string& games_dir) {
  local_steam_index local_dirs;
  WIN32_FIND_DATAA fd{};
  HANDLE h = FindFirstFileA((games_dir + "\\*").c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
      const std::string dir = games_dir + "\\" + fd.cFileName;
      auto install = inspect_steam_install(dir);
      if (!install.app_id) continue;
      auto found = local_dirs.find(install.app_id);
      if (found != local_dirs.end()) {
        const bool ready = install.state == steam_install_state::ready;
        const bool was_ready = found->second.install.state == steam_install_state::ready;
        if (was_ready && !ready) continue;
        if (was_ready == ready && found->second.dir <= dir) continue;
      }
      local_dirs[install.app_id] = {dir, std::move(install)};
    } while (FindNextFileA(h, &fd));
    FindClose(h);
  }

  return local_dirs;
}

void merge_local_steam_installs(local_steam_index local_dirs, std::vector<steam_library_item>* items) {
  auto assign_install = [](steam_library_item& item, const local_steam_entry& entry) {
    item.installed = entry.install.state == steam_install_state::ready;
    item.install_dir = entry.dir;
    if (item.downloading) return;
    item.download_pct = item.installed ? 1.0f : 0.0f;
    if (item.installed)
      item.status_text = "Ready to Play";
    else if (entry.install.state == steam_install_state::incomplete)
      item.status_text = "Install incomplete. Select Install to retry.";
    else
      item.status_text = "Windows launch executable missing or invalid. Select Install to retry.";
  };
  std::vector<uint32_t> owned_ids;
  for (auto& it : *items) {
    owned_ids.push_back(it.app_id);
    const auto found = local_dirs.find(it.app_id);
    if (found != local_dirs.end()) {
      assign_install(it, found->second);
      local_dirs.erase(found);
    } else if (!it.downloading) {
      it.installed = false;
      it.install_dir.clear();
      if (it.download_pct == 1.0f) {
        it.download_pct = 0.0f;
        it.status_text.clear();
      }
    }
  }
  // List valid side-loaded Steam titles with their local launch path.
  for (const auto& kv : local_dirs) {
    const auto& entry = kv.second;
    if (entry.install.state != steam_install_state::ready) continue;
    owned_ids.push_back(kv.first);
    steam_library_item extra;
    extra.app_id = kv.first;
    const size_t sl = entry.dir.rfind('\\');
    extra.title = sl == std::string::npos ? entry.dir : entry.dir.substr(sl + 1);
    extra.size_str = "Installed locally";
    assign_install(extra, entry);
    items->push_back(std::move(extra));
  }
  trt_steam_set_owned_appids(owned_ids.data(), (int)owned_ids.size());
}

// Enumerate off the account lock and publish only for the same session and
// install revision. A concurrent depot commit invalidates the disk snapshot.
template <class Apply>
bool with_current_local_steam_installs(const std::string& directory, uint64_t generation,
                                       Apply apply) {
  for (;;) {
    uint64_t revision;
    {
      std::lock_guard<std::mutex> lock(g_mu);
      if (generation != g_account_generation) return false;
      revision = g_install_revision;
    }
    auto local = read_local_steam_installs(directory);
    std::lock_guard<std::mutex> lock(g_mu);
    if (generation != g_account_generation) return false;
    if (revision != g_install_revision) continue;
    apply(std::move(local));
    return true;
  }
}

void fetch_remote_account_data(std::function<void()> on_library_updated) {
  ensure_winrt_mta();
  std::string refresh_tok, access_tok, games_dir, state_dir;
  uint64_t sid = 0, generation = 0;
  std::string acct_name;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    generation = g_account_generation;
    refresh_tok = g_refresh_token;
    access_tok = g_access_token;
    sid = g_acct.steamid64;
    acct_name = g_acct.account_name;
    games_dir = g_games_dir;
    state_dir = g_state_dir;
  }
  if (sid == 0 || refresh_tok.empty()) {
    with_current_local_steam_installs(games_dir, generation, [&](local_steam_index local) {
      merge_local_steam_installs(std::move(local), &g_items);
      ++g_library_revision;
      if (sid != 0 && refresh_tok.empty()) {
        g_acct.signed_in = false;
        g_acct.status_line = "Steam session expired — press Y to sign in with QR";
      }
    });
    return;
  }

  // Refresh access token via protobuf GenerateAccessTokenForApp/v1 if needed
  std::string refresh_err;
  int32_t refresh_eresult = 1;
  auto refresh_access_token = [&]() -> bool {
    if (refresh_tok.empty() || sid == 0) return false;
    pb_writer req;
    req.write_string(1, refresh_tok);
    req.write_fixed64(2, sid);
    req.write_uint32(3, 0);  // renewal_type = k_ETokenRenewalType_None
    std::vector<uint8_t> resp;
    std::string err;
    int32_t eresult = 1;
    if (!http_post_protobuf_steam(
            "https://api.steampowered.com/IAuthenticationService/GenerateAccessTokenForApp/v1/",
            req.buf, &resp, &err, &eresult)) {
      refresh_err = err;
      refresh_eresult = eresult;
      log_line(("steam: GenerateAccessTokenForApp failed: " + err +
                " (eresult=" + std::to_string(eresult) + ")").c_str());
      return false;
    }
    if (eresult != 1) {
      refresh_eresult = eresult;
      refresh_err = "eresult=" + std::to_string(eresult);
      log_line(("steam: GenerateAccessTokenForApp denied (" + refresh_err + ")").c_str());
      return false;
    }
    pb_reader rd{resp.data(), resp.size()};
    uint32_t f = 0, wt = 0;
    std::string new_acc, new_ref;
    while (rd.next(&f, &wt)) {
      if (f == 1 && wt == 2) {
        const uint8_t* p = nullptr; size_t l = 0;
        if (rd.read_bytes(&p, &l)) new_acc.assign((const char*)p, l);
      } else if (f == 2 && wt == 2) {
        const uint8_t* p = nullptr; size_t l = 0;
        if (rd.read_bytes(&p, &l)) new_ref.assign((const char*)p, l);
      } else {
        rd.skip(wt);
      }
    }
    if (new_acc.empty()) {
      refresh_err = "empty access token";
      return false;
    }
    access_tok = new_acc;
    if (!new_ref.empty()) refresh_tok = new_ref;
    std::lock_guard<std::mutex> lk(g_mu);
    if (generation != g_account_generation) return false;
    g_access_token = access_tok;
    g_refresh_token = refresh_tok;
    save_credentials(state_dir, sid, acct_name, g_acct.persona, refresh_tok,
                     access_tok);
    log_line("steam: refreshed access_token via protobuf GenerateAccessTokenForApp");
    return true;
  };
  if (access_tok.empty() ||
      steam_is_jwt_expired(access_tok, static_cast<int64_t>(time(nullptr)))) {
    refresh_access_token();
  }

  // 1) Player summary (OAuth / PlayerLinkDetails / public XML fallback)
  std::string persona = acct_name;
  auto parse_player_summaries = [&](const std::string& resp) -> std::vector<trt_steam_friend_info> {
    std::vector<trt_steam_friend_info> out;
    try {
      auto j = winrt::Windows::Data::Json::JsonObject::Parse(winrt::hstring(u8to16(resp)));
      winrt::Windows::Data::Json::JsonArray players{nullptr};
      if (j.HasKey(L"players")) {
        players = j.GetNamedArray(L"players");
      } else if (j.HasKey(L"response")) {
        auto r = j.GetNamedObject(L"response");
        if (r.HasKey(L"players")) players = r.GetNamedArray(L"players");
      }
      if (players) {
        for (uint32_t i = 0; i < players.Size() && out.size() < 64; ++i) {
          auto p = players.GetObjectAt(i);
          trt_steam_friend_info fi{};
          if (p.HasKey(L"steamid")) {
            fi.steam_id = strtoull(
                u16to8(std::wstring(p.GetNamedString(L"steamid").c_str())).c_str(),
                nullptr, 10);
          }
          if (p.HasKey(L"personaname")) {
            std::string fn = u16to8(std::wstring(p.GetNamedString(L"personaname").c_str()));
            snprintf(fi.persona, sizeof(fi.persona), "%s", fn.c_str());
          }
          fi.state = p.HasKey(L"personastate") ? (int)p.GetNamedNumber(L"personastate") : 0;
          if (p.HasKey(L"gameextrainfo")) {
            std::string gn = u16to8(std::wstring(p.GetNamedString(L"gameextrainfo").c_str()));
            snprintf(fi.game_name, sizeof(fi.game_name), "%s", gn.c_str());
            fi.state = 6;
          }
          if (fi.steam_id != 0 || fi.persona[0]) out.push_back(fi);
        }
      }
    } catch (...) {
    }
    return out;
  };
  auto parse_link_details = [&](const std::string& resp) -> std::vector<trt_steam_friend_info> {
    std::vector<trt_steam_friend_info> out;
    try {
      auto j = winrt::Windows::Data::Json::JsonObject::Parse(winrt::hstring(u8to16(resp)));
      if (!j.HasKey(L"response")) return out;
      auto r = j.GetNamedObject(L"response");
      if (!r.HasKey(L"accounts")) return out;
      auto accts = r.GetNamedArray(L"accounts");
      for (uint32_t i = 0; i < accts.Size() && out.size() < 64; ++i) {
        auto a = accts.GetObjectAt(i);
        trt_steam_friend_info fi{};
        if (a.HasKey(L"public_data")) {
          auto pd = a.GetNamedObject(L"public_data");
          if (pd.HasKey(L"steamid")) {
            fi.steam_id = strtoull(
                u16to8(std::wstring(pd.GetNamedString(L"steamid").c_str())).c_str(),
                nullptr, 10);
          }
          if (pd.HasKey(L"persona_name")) {
            std::string fn = u16to8(std::wstring(pd.GetNamedString(L"persona_name").c_str()));
            snprintf(fi.persona, sizeof(fi.persona), "%s", fn.c_str());
          }
        }
        if (a.HasKey(L"private_data")) {
          auto pr = a.GetNamedObject(L"private_data");
          if (pr.HasKey(L"persona_state")) {
            fi.state = (int)pr.GetNamedNumber(L"persona_state");
          }
        }
        if (fi.steam_id != 0 || fi.persona[0]) out.push_back(fi);
      }
    } catch (...) {
    }
    return out;
  };
  if (!access_tok.empty()) {
    std::string resp, err;
    const std::string esc_tok = u16to8(uri_escape(u8to16(access_tok)));
    std::vector<trt_steam_friend_info> self_sum;
    if (http_get_text(
            "https://api.steampowered.com/ISteamUserOAuth/GetUserSummaries/v1/?access_token=" +
                esc_tok + "&steamids=" + std::to_string(sid),
            &resp, &err)) {
      self_sum = parse_player_summaries(resp);
    }
    if (self_sum.empty() &&
        http_get_text(
            "https://api.steampowered.com/IPlayerService/GetPlayerLinkDetails/v1/?access_token=" +
                esc_tok + "&steamids[0]=" + std::to_string(sid),
            &resp, &err)) {
      self_sum = parse_link_details(resp);
    }
    if (!self_sum.empty() && self_sum[0].persona[0]) {
      persona = self_sum[0].persona;
    }
  }
  if (persona.empty() || persona == acct_name) {
    std::string xml, xerr;
    if (http_get_text("https://steamcommunity.com/profiles/" + std::to_string(sid) + "/?xml=1",
                      &xml, &xerr)) {
      const size_t open = xml.find("<steamID>");
      const size_t close = open == std::string::npos ? std::string::npos
                                                     : xml.find("</steamID>", open);
      if (open != std::string::npos && close != std::string::npos) {
        std::string name = xml.substr(open + 9, close - (open + 9));
        if (name.rfind("<![CDATA[", 0) == 0 && name.size() >= 12 &&
            name.compare(name.size() - 3, 3, "]]>") == 0) {
          name = name.substr(9, name.size() - 12);
        }
        if (!name.empty()) persona = name;
      }
    }
  }
  {
    std::lock_guard<std::mutex> lk(g_mu);
    if (generation != g_account_generation) return;
    if (!persona.empty()) g_acct.persona = persona;
    g_acct.signed_in = true;
    trt_steam_set_identity(std::to_string(sid).c_str(), g_acct.persona.c_str());
    save_credentials(state_dir, sid, acct_name, g_acct.persona, refresh_tok,
                     access_tok);
  }

  // 2) Owned Games (requires valid access_token; auto-refresh & retry once if stale)
  std::vector<steam_library_item> fetched_items;
  bool owned_ok = false;
  std::string owned_err;
  if (access_tok.empty()) {
    owned_err = refresh_err.empty() ? "access token unavailable" : ("session refresh failed: " + refresh_err);
  }
  for (int attempt = 0; attempt < 2 && !access_tok.empty(); ++attempt) {
    std::string resp, err;
    std::string url =
        "https://api.steampowered.com/IPlayerService/GetOwnedGames/v1/?"
        "access_token=" +
        u16to8(uri_escape(u8to16(access_tok))) + "&steamid=" + std::to_string(sid) +
        "&include_appinfo=1&include_played_free_games=1&include_free_sub=1"
        "&skip_unvetted_apps=false";
    if (!http_get_text(url, &resp, &err)) {
      owned_err = err;
      log_line(("steam: GetOwnedGames failed (" + err + ")").c_str());
      if (attempt == 0 && refresh_access_token()) continue;
      if (!refresh_err.empty()) owned_err += " (" + refresh_err + ")";
      break;
    }
    try {
      auto j = winrt::Windows::Data::Json::JsonObject::Parse(
          winrt::hstring(u8to16(resp)));
      auto r = j.GetNamedObject(L"response");
      owned_ok = true;
      if (r.HasKey(L"games")) {
        auto games = r.GetNamedArray(L"games");
        for (uint32_t i = 0; i < games.Size(); ++i) {
          auto g = games.GetObjectAt(i);
          steam_library_item it;
          it.app_id = (uint32_t)g.GetNamedNumber(L"appid");
          it.title = g.HasKey(L"name")
                         ? u16to8(std::wstring(g.GetNamedString(L"name").c_str()))
                         : ("App " + std::to_string(it.app_id));
          int mins = g.HasKey(L"playtime_forever")
                         ? (int)g.GetNamedNumber(L"playtime_forever")
                         : 0;
          it.size_str = mins > 0 ? (std::to_string(mins / 60) + "h played")
                                 : "Steam Purchase";
          fetched_items.push_back(std::move(it));
        }
        std::sort(fetched_items.begin(), fetched_items.end(),
                  [](const steam_library_item& a, const steam_library_item& b) {
                    return a.title < b.title;
                  });
        char msg[128];
        snprintf(msg, sizeof(msg),
                 "steam: loaded %zu owned games for SteamID %llu",
                 fetched_items.size(), (unsigned long long)sid);
        log_line(msg);
      } else {
        log_line("steam: GetOwnedGames returned empty response.games");
      }
    } catch (...) {
      owned_err = "GetOwnedGames JSON parse failed";
      log_line("steam: GetOwnedGames JSON parse exception");
    }
    break;
  }

  // 3) Friends List + Friend Summaries (OAuth endpoints; no WebAPI key required)
  if (!access_tok.empty()) {
    std::string resp, err;
    const std::string esc_tok = u16to8(uri_escape(u8to16(access_tok)));
    std::string url =
        "https://api.steampowered.com/ISteamUserOAuth/GetFriendList/v1/?"
        "access_token=" +
        esc_tok + "&steamid=" + std::to_string(sid) + "&relationship=friend";
    if (http_get_text(url, &resp, &err)) {
      try {
        auto j = winrt::Windows::Data::Json::JsonObject::Parse(
            winrt::hstring(u8to16(resp)));
        winrt::Windows::Data::Json::JsonArray fl{nullptr};
        if (j.HasKey(L"friends")) {
          fl = j.GetNamedArray(L"friends");
        } else if (j.HasKey(L"friendslist")) {
          auto flobj = j.GetNamedObject(L"friendslist");
          if (flobj.HasKey(L"friends")) fl = flobj.GetNamedArray(L"friends");
        }
        std::vector<std::string> friend_ids;
        if (fl) {
          uint32_t n = std::min<uint32_t>(fl.Size(), 32);
          for (uint32_t i = 0; i < n; ++i) {
            auto fo = fl.GetObjectAt(i);
            if (fo.HasKey(L"steamid")) {
              friend_ids.push_back(
                  u16to8(std::wstring(fo.GetNamedString(L"steamid").c_str())));
            }
          }
        }
        if (!friend_ids.empty()) {
          std::string ids_csv;
          std::string link_qs;
          for (size_t i = 0; i < friend_ids.size(); ++i) {
            if (i > 0) ids_csv += ',';
            ids_csv += friend_ids[i];
            link_qs += "&steamids[" + std::to_string(i) + "]=" + friend_ids[i];
          }
          std::string sresp, serr;
          std::vector<trt_steam_friend_info> finfos;
          if (http_get_text(
                  "https://api.steampowered.com/ISteamUserOAuth/GetUserSummaries/v1/?access_token=" +
                      esc_tok + "&steamids=" + ids_csv,
                  &sresp, &serr)) {
            finfos = parse_player_summaries(sresp);
          }
          if (finfos.empty() &&
              http_get_text(
                  "https://api.steampowered.com/IPlayerService/GetPlayerLinkDetails/v1/?access_token=" +
                      esc_tok + link_qs,
                  &sresp, &serr)) {
            finfos = parse_link_details(sresp);
          }
          if (!finfos.empty()) {
            // Sort online/in-game friends first
            std::sort(finfos.begin(), finfos.end(),
                      [](const trt_steam_friend_info& a,
                         const trt_steam_friend_info& b) {
                        int sa = (a.game_name[0] ? 2 : (a.state > 0 ? 1 : 0));
                        int sb = (b.game_name[0] ? 2 : (b.state > 0 ? 1 : 0));
                        return sa > sb;
                      });
            std::lock_guard<std::mutex> lock(g_mu);
            if (generation != g_account_generation) return;
            trt_steam_set_friends(finfos.data(), (int)finfos.size());
          }
        }
      } catch (...) {
      }
    } else {
      log_line(("steam: GetFriendList failed (" + err + ")").c_str());
    }
  }

  if (!with_current_local_steam_installs(games_dir, generation, [&](local_steam_index local) {
    if (!fetched_items.empty() || owned_ok) {
      merge_local_steam_installs(std::move(local), &fetched_items);
      if (g_active_download && !g_install_committed &&
          g_active_download_account == g_acct.steamid64) {
        const auto active = std::find_if(g_items.begin(), g_items.end(),
            [](const auto& item) { return item.app_id == g_active_download; });
        const auto fresh = std::find_if(fetched_items.begin(), fetched_items.end(),
            [](const auto& item) { return item.app_id == g_active_download; });
        if (active != g_items.end() && fresh != fetched_items.end()) {
          fresh->downloading = active->downloading;
          fresh->download_pct = active->download_pct;
          fresh->status_text = active->status_text;
        }
      }
      g_items = std::move(fetched_items);
    } else {
      merge_local_steam_installs(std::move(local), &g_items);
    }
    ++g_library_revision;
    if (!owned_ok && !owned_err.empty()) {
      if (refresh_eresult == 5 || refresh_eresult == 15 || refresh_eresult == 17 ||
          refresh_eresult == 42 || owned_err.find("HTTP 401") != std::string::npos) {
        g_acct.status_line = "Steam session expired — press Y to re-link with QR";
      } else {
        g_acct.status_line = "Steam library sync failed (" + owned_err + ")";
      }
    } else {
      g_acct.status_line = "steam: signed in as " +
                           (g_acct.persona.empty() ? g_acct.account_name
                                                   : g_acct.persona) +
                           " (" + std::to_string(g_items.size()) + " titles)";
    }
  })) return;
  if (on_library_updated) on_library_updated();
}

} // namespace

void steam_client_init(const std::string& state_dir,
                       const std::string& games_dir) {
  {
    std::lock_guard<std::mutex> lk(g_mu);
    g_state_dir = state_dir;
    g_games_dir = games_dir;
    g_acct = {};
    g_acct.status_line = "press Y to sign in with Steam QR";
  }

  // Load persisted Steam account token if available
  FILE* fp = fopen(token_file_path(state_dir).c_str(), "rb");
  if (fp) {
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    std::string raw;
    if (sz > 0 && sz < 65536) {
      raw.resize((size_t)sz);
      fread(&raw[0], 1, (size_t)sz, fp);
    }
    fclose(fp);
    if (!raw.empty() && raw[0] == '{') {
      try {
        auto obj = winrt::Windows::Data::Json::JsonObject::Parse(
            winrt::hstring(u8to16(raw)));
        std::lock_guard<std::mutex> lk(g_mu);
        if (obj.HasKey(L"refresh_token"))
          g_refresh_token =
              u16to8(std::wstring(obj.GetNamedString(L"refresh_token").c_str()));
        if (obj.HasKey(L"access_token"))
          g_access_token =
              u16to8(std::wstring(obj.GetNamedString(L"access_token").c_str()));
        if (obj.HasKey(L"account_name"))
          g_acct.account_name =
              u16to8(std::wstring(obj.GetNamedString(L"account_name").c_str()));
        if (obj.HasKey(L"persona"))
          g_acct.persona =
              u16to8(std::wstring(obj.GetNamedString(L"persona").c_str()));
        if (obj.HasKey(L"steamid64"))
          g_acct.steamid64 = strtoull(
              u16to8(std::wstring(obj.GetNamedString(L"steamid64").c_str()))
                  .c_str(),
              nullptr, 10);
      } catch (...) {
      }
    } else if (!raw.empty()) {
      std::lock_guard<std::mutex> lk(g_mu);
      g_refresh_token = raw;
      g_acct.steamid64 = extract_steamid_from_jwt(raw);
    }
  }

  trt_steam_identity id{};
  if (trt_steam_auth_load(state_dir, &id) && id.signed_in) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_acct.steamid64 == 0)
      g_acct.steamid64 = strtoull(id.steamid64.c_str(), nullptr, 10);
    if (g_acct.persona.empty()) g_acct.persona = id.persona;
  }

  bool do_refresh = false;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    merge_local_steam_installs(read_local_steam_installs(games_dir), &g_items);
    ++g_library_revision;
    if (g_acct.steamid64 != 0 || !g_refresh_token.empty()) {
      if (g_acct.steamid64 == 0)
        g_acct.steamid64 = extract_steamid_from_jwt(g_refresh_token);
      if (g_acct.steamid64 != 0 && !g_refresh_token.empty()) {
        g_acct.signed_in = true;
        trt_steam_set_identity(std::to_string(g_acct.steamid64).c_str(),
                               g_acct.persona.empty() ? g_acct.account_name.c_str()
                                                      : g_acct.persona.c_str());
        g_acct.status_line = "steam: signed in as " +
                             (g_acct.persona.empty() ? std::to_string(g_acct.steamid64)
                                                     : g_acct.persona);
        do_refresh = true;
      } else if (g_acct.steamid64 != 0) {
        g_acct.signed_in = false;
        g_acct.status_line = "Steam session expired — press Y to sign in with QR";
      }
    }
  }
  if (do_refresh) {
    std::thread([] { fetch_remote_account_data(nullptr); }).detach();
  }
}

void steam_client_sign_out() {
  {
    std::lock_guard<std::mutex> lk(g_mu);
    ++g_account_generation;
    g_social = {};
    g_download_queue.clear();
    if (g_active_download && !g_install_committed) g_cancel_download = true;
    DeleteFileA(token_file_path(g_state_dir).c_str());
    trt_steam_auth_sign_out(g_state_dir);
    trt_steam_set_identity(nullptr, nullptr);
    trt_steam_set_friends(nullptr, 0);
    trt_steam_set_owned_appids(nullptr, 0);
    g_refresh_token.clear();
    g_access_token.clear();
    g_acct = {};
    g_acct.status_line = "steam: signed out — press Y to sign in";
    g_items.clear();
    ++g_library_revision;
  }
  steam_client_rescan_local();
}

void steam_client_rescan_local() {
  g_local_scan_requested.store(true);
  if (g_local_scan_running.exchange(true)) return;
  try {
    std::thread([] {
      do {
        g_local_scan_requested.store(false);
        try {
          uint64_t generation;
          std::string directory;
          {
            std::lock_guard<std::mutex> lock(g_mu);
            generation = g_account_generation;
            directory = g_games_dir;
          }
          with_current_local_steam_installs(directory, generation, [](local_steam_index local) {
            merge_local_steam_installs(std::move(local), &g_items);
            ++g_library_revision;
          });
        } catch (...) {
          log_line("steam: local install scan failed");
        }
        g_local_scan_running.store(false);
      } while (g_local_scan_requested.load() && !g_local_scan_running.exchange(true));
    }).detach();
  } catch (...) {
    g_local_scan_running.store(false);
    log_line("steam: could not start local install scan");
  }
}

void steam_client_tick_social() {
  uint64_t generation, account_id;
  std::string account, token;
  {
    std::unique_lock<std::mutex> lock(g_mu, std::try_to_lock);
    if (!lock.owns_lock() || !g_acct.signed_in || g_acct.busy || g_acct.account_name.empty() ||
        g_refresh_token.empty() || g_social_running ||
        (g_social_generation == g_account_generation &&
         (g_social.needs_relink || GetTickCount64() < g_social_retry_after)))
      return;
    generation = g_account_generation;
    account_id = g_acct.steamid64;
    account = g_acct.account_name;
    token = g_refresh_token;
    if (g_social_generation != generation) g_social = {};
    g_social_generation = generation;
    g_social_running = true;
    g_social.status = "Connecting to Steam friends…";
  }
  try {
    std::thread(run_steam_social, generation, account_id,
                std::move(account), std::move(token)).detach();
  } catch (...) {
    finish_steam_social(generation, "Could not start Steam friends session");
  }
}

steam_social_snapshot steam_client_social() {
  std::lock_guard<std::mutex> lock(g_mu);
  if (!g_acct.signed_in || g_social_generation != g_account_generation) return {};
  return g_social;
}

void steam_client_refresh_remote(std::function<void()> on_library_updated) {
  std::thread([cb = std::move(on_library_updated)]() {
    ensure_winrt_mta();
    bool signed_in = false;
    {
      std::lock_guard<std::mutex> lk(g_mu);
      signed_in = g_acct.signed_in && g_acct.steamid64 != 0 && !g_refresh_token.empty();
      if (!signed_in && !g_acct.busy)
        g_acct.status_line = "Sign in with Steam QR (press Y) to load your library";
    }
    if (signed_in) {
      fetch_remote_account_data(cb);
    } else {
      steam_client_rescan_local();
      if (cb) cb();
    }
  }).detach();
}

void steam_client_begin_qr(std::function<void()> on_library_updated) {
  uint64_t generation;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_acct.busy) return;
    generation = ++g_account_generation;
    g_acct.busy = true;
    g_acct.qr_url.clear();
    g_acct.status_line = "steam: requesting QR login challenge…";
  }
  std::thread([generation, cb = std::move(on_library_updated)]() {
    try {
      ensure_winrt_mta();

      // CAuthentication_BeginAuthSessionViaQR_Request (binary protobuf)
      pb_writer dev;
      dev.write_string(1, "Tiramisu Xbox");
      dev.write_uint32(2, 1);   // platform_type = SteamClient
      dev.write_uint32(3, 16);  // os_type = Win10/11
      pb_writer req;
      req.write_string(1, "Tiramisu Xbox");
      req.write_uint32(2, 1);   // platform_type = SteamClient
      req.write_bytes(3, dev.buf.data(), dev.buf.size());

      std::vector<uint8_t> resp;
      std::string err;
      int32_t begin_er = 1;
      if (!http_post_protobuf_steam(
              "https://api.steampowered.com/IAuthenticationService/BeginAuthSessionViaQR/v1/",
              req.buf, &resp, &err, &begin_er) ||
          begin_er != 1) {
        if (err.empty()) err = "eresult=" + std::to_string(begin_er);
        log_line(("steam: BeginAuthSessionViaQR failed: " + err).c_str());
        std::lock_guard<std::mutex> lk(g_mu);
        if (generation != g_account_generation) return;
        g_acct.status_line = "steam QR request failed: " + err;
        g_acct.busy = false;
        return;
      }

      uint64_t client_id = 0;
      std::string challenge;
      std::vector<uint8_t> request_id;
      float interval_sec = 5.0f;
      {
        pb_reader rd{resp.data(), resp.size()};
        uint32_t f = 0, wt = 0;
        while (rd.next(&f, &wt)) {
          if (f == 1 && wt == 0) {
            rd.read_varint(&client_id);
          } else if (f == 2 && wt == 2) {
            const uint8_t* p = nullptr; size_t l = 0;
            if (rd.read_bytes(&p, &l)) challenge.assign((const char*)p, l);
          } else if (f == 3 && wt == 2) {
            const uint8_t* p = nullptr; size_t l = 0;
            if (rd.read_bytes(&p, &l)) request_id.assign(p, p + l);
          } else if (f == 4 && wt == 5 && rd.pos + 4 <= rd.len) {
            std::memcpy(&interval_sec, rd.p + rd.pos, 4);
            rd.pos += 4;
          } else {
            rd.skip(wt);
          }
        }
      }
      if (client_id == 0 || challenge.empty() || request_id.empty()) {
        log_line("steam: BeginAuthSessionViaQR returned incomplete protobuf");
        std::lock_guard<std::mutex> lk(g_mu);
        if (generation != g_account_generation) return;
        g_acct.status_line = "steam QR decode error — press Y to retry";
        g_acct.busy = false;
        return;
      }
      {
        log_line("steam: QR ready");
        std::lock_guard<std::mutex> lk(g_mu);
        if (generation != g_account_generation) return;
        g_acct.qr_url = challenge;
        g_acct.status_line = "Scan QR with the Steam Mobile app to sign in";
      }

      const DWORD poll_ms =
          (DWORD)std::clamp((int)(interval_sec * 1000.0f), 3000, 7000);
      int consecutive_errors = 0;
      for (int i = 0; i < 45; ++i) {
        Sleep(poll_ms);
        {
          std::lock_guard<std::mutex> lock(g_mu);
          if (generation != g_account_generation) return;
        }
        pb_writer preq;
        preq.write_uint64(1, client_id);
        preq.write_bytes(2, request_id.data(), request_id.size());
        std::vector<uint8_t> presp;
        std::string perr;
        int32_t per = 1;
        if (!http_post_protobuf_steam(
                "https://api.steampowered.com/IAuthenticationService/PollAuthSessionStatus/v1/",
                preq.buf, &presp, &perr, &per)) {
          if (++consecutive_errors >= 5) {
            std::lock_guard<std::mutex> lk(g_mu);
            if (generation != g_account_generation) return;
            g_acct.qr_url.clear();
            g_acct.status_line = "Steam QR poll failed (" + perr + ") — press Y to retry";
            g_acct.busy = false;
            return;
          }
          continue;
        }
        consecutive_errors = 0;
        if (per == 42 || per == 27 || per == 15 || per == 8 || per == 5) {
          std::lock_guard<std::mutex> lk(g_mu);
          if (generation != g_account_generation) return;
          g_acct.qr_url.clear();
          g_acct.status_line =
              (per == 15)
                  ? "Steam QR sign-in denied on mobile app — press Y to retry"
                  : "Steam QR expired (eresult=" + std::to_string(per) +
                        ") — press Y to generate a new code";
          g_acct.busy = false;
          return;
        }
        uint64_t new_cid = 0;
        std::string new_url, ref, acc, aname;
        pb_reader prd{presp.data(), presp.size()};
        uint32_t pf = 0, pwt = 0;
        while (prd.next(&pf, &pwt)) {
          if (pf == 1 && pwt == 0) {
            prd.read_varint(&new_cid);
          } else if (pf == 2 && pwt == 2) {
            const uint8_t* p = nullptr; size_t l = 0;
            if (prd.read_bytes(&p, &l)) new_url.assign((const char*)p, l);
          } else if (pf == 3 && pwt == 2) {
            const uint8_t* p = nullptr; size_t l = 0;
            if (prd.read_bytes(&p, &l)) ref.assign((const char*)p, l);
          } else if (pf == 4 && pwt == 2) {
            const uint8_t* p = nullptr; size_t l = 0;
            if (prd.read_bytes(&p, &l)) acc.assign((const char*)p, l);
          } else if (pf == 6 && pwt == 2) {
            const uint8_t* p = nullptr; size_t l = 0;
            if (prd.read_bytes(&p, &l)) aname.assign((const char*)p, l);
          } else {
            prd.skip(pwt);
          }
        }
        if (new_cid != 0) client_id = new_cid;
        if (!new_url.empty()) {
          std::lock_guard<std::mutex> lk(g_mu);
          if (generation != g_account_generation) return;
          g_acct.qr_url = new_url;
        }
        if (!ref.empty()) {
          uint64_t sid = extract_steamid_from_jwt(acc.empty() ? ref : acc);
          if (sid == 0) sid = extract_steamid_from_jwt(ref);
          if (sid == 0) {
            log_line("steam: QR token missing SteamID subject");
            std::lock_guard<std::mutex> lk(g_mu);
            if (generation != g_account_generation) return;
            g_acct.qr_url.clear();
            g_acct.status_line = "Steam token missing SteamID — press Y to retry";
            g_acct.busy = false;
            return;
          }
          char okmsg[192];
          snprintf(okmsg, sizeof(okmsg),
                   "steam: signed in! account=%s steamid=%llu",
                   aname.c_str(), (unsigned long long)sid);
          log_line(okmsg);
          {
            std::lock_guard<std::mutex> lk(g_mu);
            if (generation != g_account_generation) return;
            if (g_acct.steamid64 && g_acct.steamid64 != sid) {
              g_download_queue.clear();
              if (g_active_download && !g_install_committed) g_cancel_download = true;
              g_items.clear();
              ++g_library_revision;
              trt_steam_set_owned_appids(nullptr, 0);
              trt_steam_set_friends(nullptr, 0);
            }
            g_refresh_token = ref;
            g_access_token = acc;
            g_acct.steamid64 = sid;
            g_acct.account_name = aname;
            g_acct.persona = aname;
            g_acct.signed_in = true;
            g_acct.qr_url.clear();
            g_acct.status_line = "Signed in — loading your Steam library…";
            save_credentials(g_state_dir, sid, aname, g_acct.persona, ref, acc);
          }
          fetch_remote_account_data(cb);
          std::lock_guard<std::mutex> lk(g_mu);
          if (generation != g_account_generation) return;
          g_acct.busy = false;
          return;
        }
      }
      std::lock_guard<std::mutex> lk(g_mu);
      if (generation != g_account_generation) return;
      g_acct.qr_url.clear();
      g_acct.status_line = "Steam QR expired — press Y to generate a new code";
    } catch (winrt::hresult_error const& e) {
      std::lock_guard<std::mutex> lk(g_mu);
      if (generation != g_account_generation) return;
      g_acct.qr_url.clear();
      g_acct.status_line = "steam auth error: " +
                           u16to8(std::wstring(e.message().c_str()));
    } catch (...) {
      std::lock_guard<std::mutex> lk(g_mu);
      if (generation != g_account_generation) return;
      g_acct.qr_url.clear();
      g_acct.status_line = "steam auth error";
    }
    std::lock_guard<std::mutex> lk(g_mu);
    if (generation != g_account_generation) return;
    g_acct.busy = false;
  }).detach();
}

static void start_steam_download(steam_download_job job);

static void start_next_steam_download() {
  steam_download_job job{};
  {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_active_download || g_download_queue.empty() || !g_acct.signed_in) return;
    job = std::move(g_download_queue.front());
    g_download_queue.pop_front();
    g_active_download = job.app_id;
    g_active_download_account = job.steamid;
    ++g_library_revision;
    g_cancel_download = false;
    g_install_committed = false;
  }
  start_steam_download(std::move(job));
}

static bool steam_download_cancelled() {
  std::lock_guard<std::mutex> lock(g_mu);
  return g_cancel_download;
}

static void finish_steam_download() {
  {
    std::lock_guard<std::mutex> lock(g_mu);
    g_active_download = 0;
    g_active_download_account = 0;
    ++g_library_revision;
    g_cancel_download = false;
    g_install_committed = false;
  }
  start_next_steam_download();
}

bool steam_client_download_app(uint32_t app_id, std::function<void()> on_complete) {
  {
    std::lock_guard<std::mutex> lock(g_mu);
    if (!app_id) return false;
    if (!g_acct.signed_in || g_refresh_token.empty()) {
      g_acct.status_line = "Sign in with Steam QR (press Y) to install games";
      return false;
    }
    if ((app_id == g_active_download && g_acct.steamid64 == g_active_download_account) ||
        std::any_of(g_download_queue.begin(),
        g_download_queue.end(), [app_id](const auto& job) { return job.app_id == app_id; }))
      return true;  // repeat requests are idempotent
    const auto item = std::find_if(g_items.begin(), g_items.end(),
        [app_id](const auto& entry) { return entry.app_id == app_id; });
    if (item == g_items.end() || item->installed) return false;
    if (g_download_queue.size() >= k_max_queued_downloads) {
      item->status_text = "Download queue full (32 max)";
      ++g_library_revision;
      return false;
    }
    g_download_queue.push_back({app_id, g_acct.steamid64, std::move(on_complete)});
    ++g_library_revision;
  }
  start_next_steam_download();
  return true;
}

bool steam_client_cancel_download(uint32_t app_id) {
  std::lock_guard<std::mutex> lock(g_mu);
  if (app_id && app_id == g_active_download && !g_install_committed &&
      g_acct.steamid64 == g_active_download_account) {
    g_cancel_download = true;
    ++g_library_revision;
    return true;
  }
  const auto job = std::find_if(g_download_queue.begin(), g_download_queue.end(),
      [app_id](const auto& entry) { return entry.app_id == app_id; });
  if (job == g_download_queue.end()) return false;
  g_download_queue.erase(job);
  ++g_library_revision;
  for (auto& item : g_items)
    if (item.app_id == app_id) item.status_text = "Download cancelled";
  return true;
}

static void start_steam_download(steam_download_job job) {
  const uint32_t app_id = job.app_id;
  const uint64_t sid = job.steamid;
  auto on_complete = std::move(job.complete);
  auto set_item_state = [app_id, sid](bool downloading, float pct,
                                 const std::string& st, bool installed = false,
                                 const std::string& idir = "") {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_acct.signed_in || g_acct.steamid64 != sid) return;
    ++g_library_revision;
    for (auto& it : g_items) {
      if (it.app_id == app_id) {
        it.downloading = downloading;
        it.download_pct = pct;
        it.status_text = st;
        if (installed) {
          it.installed = true;
          if (!idir.empty()) it.install_dir = idir;
        }
        break;
      }
    }
    if (g_acct.signed_in) g_acct.status_line = st;
  };

  std::string ref_tok, acct_name, games_dir, title;
  {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_acct.signed_in && g_acct.steamid64 == sid) ref_tok = g_refresh_token;
    acct_name = g_acct.account_name;
    games_dir = g_games_dir;
    for (const auto& it : g_items) {
      if (it.app_id == app_id) title = it.title;
    }
  }
  if (ref_tok.empty() || sid == 0 || steam_download_cancelled()) {
    set_item_state(false, 0.0f, "Download cancelled or Steam signed out");
    finish_steam_download();
    return;
  }
  if (acct_name.empty()) {
    set_item_state(false, 0.0f, "Steam account name missing — press Y to re-link QR");
    finish_steam_download();
    return;
  }
  if (title.empty()) title = "SteamApp_" + std::to_string(app_id);

  set_item_state(true, 0.02f, "steam: connecting to CM servers…");
  try {
    std::thread([=]() {
    struct download_scope { ~download_scope() { finish_steam_download(); } } done;
    auto fail = [&](const std::string& msg) {
      const auto status = steam_download_cancelled() ? std::string("Download cancelled") : msg;
      log_line(("steam_dl[" + std::to_string(app_id) + "]: " + status).c_str());
      set_item_state(false, 0.0f, status);
    };
    try {
      ensure_winrt_mta();

      std::string cm_err;
      const auto cm = connect_steam_cm(sid, acct_name, ref_tok,
                                      steam_download_cancelled, {}, cm_err);
      if (!cm) return fail(cm_err);

      set_item_state(true, 0.06f, "steam: fetching Windows depot list…");

      auto fetch_appinfo_once = [&](uint32_t info_app, uint64_t pics_token,
                                    pics_app_info_reply* out) {
        pb_writer app_msg;
        app_msg.write_uint32(1, info_app);
        if (pics_token != 0) app_msg.write_uint64(2, pics_token);
        pb_writer req;
        req.write_bytes(2, app_msg.buf.data(), app_msg.buf.size());
        req.write_uint32(7, 1);  // single_response
        const uint64_t job = cm->job_seq++;
        if (!cm->send_proto(8903 /* ClientPICSProductInfoRequest */, {}, req, job))
          return false;

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(12);
        do {
          const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
              deadline - std::chrono::steady_clock::now()).count();
          if (remaining <= 0 || steam_download_cancelled()) return false;
          std::vector<uint8_t> response;
          if (!cm->recv_emsg(8904 /* ClientPICSProductInfoResponse */, &response,
                             static_cast<int>(remaining), job) ||
              !parse_pics_app_info(response, info_app, out)) return false;
        } while (out->response_pending && out->buffer.empty() && !out->missing_token);
        return true;
      };

      auto fetch_appinfo = [&](uint32_t info_app, std::string* error) -> std::string {
        pics_app_info_reply info;
        if (!fetch_appinfo_once(info_app, 0, &info)) {
          *error = "could not read Steam app information for app " + std::to_string(info_app);
          return {};
        }
        if (info.missing_token) {
          pb_writer request;
          request.write_uint32(2, info_app);  // appids
          const uint64_t job = cm->job_seq++;
          std::vector<uint8_t> response;
          if (!cm->send_proto(8905 /* ClientPICSAccessTokenRequest */, {}, request, job) ||
              !cm->recv_emsg(8906 /* ClientPICSAccessTokenResponse */, &response, 12000, job)) {
            *error = "Steam app token request failed for app " + std::to_string(info_app);
            return {};
          }
          const uint64_t token = parse_pics_app_access_token(response, info_app);
          if (!token) {
            *error = "Steam did not grant app metadata access for app " + std::to_string(info_app);
            return {};
          }
          if (!fetch_appinfo_once(info_app, token, &info) || info.missing_token) {
            *error = "Steam app information retry failed for app " + std::to_string(info_app);
            return {};
          }
        }
        if (info.buffer.empty())
          *error = "Steam returned no app information for app " + std::to_string(info_app);
        return std::move(info.buffer);
      };

      std::unordered_map<uint32_t, std::string> appinfo;
      std::string appinfo_error;
      auto base_appinfo = fetch_appinfo(app_id, &appinfo_error);
      if (base_appinfo.empty()) return fail(appinfo_error);
      appinfo.emplace(app_id, std::move(base_appinfo));
      trt_steam_app_content content;
      if (!trt_steam_parse_app_content(appinfo.at(app_id), &content))
        return fail("no supported public Windows depots found in Steam appinfo");
      const auto& main_exe_rel = content.executable;

      steam_download_http depot_http;
      // CDN hosts are shared. License keys, request codes and tokens are
      // resolved for each depot before committing the combined install.
      std::vector<std::string> cdn_hosts;
      std::vector<std::string> cdn_vhosts;
      {
        std::string resp, err;
        if (http_get_text(
                "https://api.steampowered.com/IContentServerDirectoryService/GetServersForSteamPipe/v1/?cell_id=0",
                &resp, &err)) {
          try {
            auto j = winrt::Windows::Data::Json::JsonObject::Parse(
                winrt::hstring(u8to16(resp)));
            auto svs =
                j.GetNamedObject(L"response").GetNamedArray(L"servers");
            std::vector<steam_cdn_server> candidates;
            for (uint32_t i = 0; i < svs.Size(); ++i) {
              auto s = svs.GetObjectAt(i);
              if (!s.HasKey(L"host")) continue;
              steam_cdn_server cs;
              cs.host = u16to8(std::wstring(s.GetNamedString(L"host").c_str()));
              cs.vhost = s.HasKey(L"vhost")
                             ? u16to8(std::wstring(s.GetNamedString(L"vhost").c_str()))
                             : cs.host;
              if (s.HasKey(L"type"))
                cs.type = u16to8(std::wstring(s.GetNamedString(L"type").c_str()));
              if (s.HasKey(L"https_support"))
                cs.https_support = u16to8(
                    std::wstring(s.GetNamedString(L"https_support").c_str()));
              if (s.HasKey(L"weighted_load"))
                cs.weighted_load = (int)s.GetNamedNumber(L"weighted_load");
              if (s.HasKey(L"allowed_app_ids")) {
                auto aa = s.GetNamedArray(L"allowed_app_ids");
                for (uint32_t ai = 0; ai < aa.Size(); ++ai) {
                  cs.allowed_app_ids.push_back((uint32_t)aa.GetNumberAt(ai));
                }
              }
              candidates.push_back(std::move(cs));
            }
            select_cdn_servers(candidates, app_id, 6, &cdn_hosts, &cdn_vhosts);
          } catch (...) {
          }
        }
      }
      if (cdn_hosts.empty()) {
        cdn_hosts.push_back("cache1-iad1.steamcontent.com");
        cdn_vhosts.push_back(cdn_hosts.back());
      }

      std::vector<depot_download_t> downloads;
      for (auto depot : content.depots) {
        const uint32_t depot_id = depot.id;
        auto fail_depot = [&](const std::string& msg) {
          fail("depot " + std::to_string(depot_id) + ": " + msg);
        };
        depot_download_t download;
        download.id = depot_id;
        // 5) Depot decryption key (proves ownership!)
        set_item_state(true, 0.10f, "steam: requesting depot license key…");
        {
          auto request_depot_key = [&](uint32_t key_app_id, uint32_t* out_eresult) -> bool {
            *out_eresult = 2;
            pb_writer kreq;
            kreq.write_uint32(1, depot_id);
            kreq.write_uint32(2, key_app_id);
            cm->send_proto(5438 /* ClientGetDepotDecryptionKey */, {}, kreq);

            std::vector<uint8_t> resp;
            if (!cm->recv_emsg(5439 /* ClientGetDepotDecryptionKeyResponse */,
                               &resp)) {
              return false;
            }
            uint32_t reply_depot = 0;
            bool got_key = false;
            pb_reader kr{resp.data(), resp.size()};
            uint32_t f, wt;
            while (kr.next(&f, &wt)) {
              if (f == 1 && wt == 0) {
                uint64_t v = 0;
                kr.read_varint(&v);
                *out_eresult = (uint32_t)v;
              } else if (f == 2 && wt == 0) {
                uint64_t v = 0;
                kr.read_varint(&v);
                reply_depot = static_cast<uint32_t>(v);
              } else if (f == 3 && wt == 2) {
                const uint8_t* kp = nullptr;
                size_t kl = 0;
                kr.read_bytes(&kp, &kl);
                if (kl == 32) {
                  std::memcpy(download.key.data(), kp, download.key.size());
                  got_key = true;
                }
              } else {
                kr.skip(wt);
              }
            }
            if (reply_depot && reply_depot != depot_id) {
              *out_eresult = 2;
              return false;
            }
            return (*out_eresult == 1 && got_key);
          };

          uint32_t eresult = 0;
          bool key_ok = request_depot_key(app_id, &eresult);
          if (!key_ok && depot.source_app != 0 && depot.source_app != app_id &&
              (eresult == 15 || eresult == 24)) {
            key_ok = request_depot_key(depot.source_app, &eresult);
          }
          if (!key_ok) {
            if (depot.optional_dlc && (eresult == 15 || eresult == 24)) {
              log_line(("steam_dl: skipping unlicensed optional depot " +
                        std::to_string(depot_id)).c_str());
              continue;
            }
            return fail_depot(eresult == 2
                                  ? "depot decryption key timeout"
                                  : ("Steam denied depot key (eresult=" +
                                     std::to_string(eresult) + ")"));
          }
        }

        uint32_t manifest_app = app_id;
        std::vector<uint32_t> visited{app_id};
        while (depot.source_app) {
          const uint32_t source = depot.source_app;
          if (visited.size() >= 16 ||
              std::find(visited.begin(), visited.end(), source) != visited.end())
            return fail_depot("invalid shared depot reference chain");
          visited.push_back(source);
          manifest_app = source;
          if (depot.manifest) break;
          auto cached = appinfo.find(source);
          if (cached == appinfo.end()) {
            auto shared_appinfo = fetch_appinfo(source, &appinfo_error);
            if (shared_appinfo.empty()) return fail_depot(appinfo_error);
            cached = appinfo.emplace(source, std::move(shared_appinfo)).first;
          }
          trt_steam_depot resolved;
          if (!trt_steam_find_public_depot(cached->second, depot_id, &resolved))
            return fail_depot("shared depot public manifest not found");
          depot.manifest = resolved.manifest;
          depot.size = resolved.size;
          depot.source_app = depot.manifest ? 0 : resolved.source_app;
        }
        const uint64_t manifest_id = depot.manifest;
        if (!manifest_id) return fail_depot("missing public manifest");
        // The manifest request code is granted by the CM against the logged-on
        // session. Without it, SteamPipe CDN rejects manifest requests with 401.
        uint64_t manifest_code = 0;
        std::string manifest_code_err;
        {
          pb_writer mreq;
          mreq.write_uint32(1, manifest_app);
          mreq.write_uint32(2, depot_id);
          mreq.write_uint64(3, manifest_id);
          // Public branch is represented by omitting app_branch; SteamKit
          // explicitly clears "public" because the CM expects it absent.
          std::vector<uint8_t> mresp;
          if (cm->unified_call(
                  "ContentServerDirectory.GetManifestRequestCode#1", mreq,
                  &mresp, &manifest_code_err)) {
            pb_reader mr{mresp.data(), mresp.size()};
            uint32_t f = 0, wt = 0;
            while (mr.next(&f, &wt)) {
              if (f == 1 && wt == 0) {
                uint64_t v = 0;
                mr.read_varint(&v);
                manifest_code = v;
              } else {
                mr.skip(wt);
              }
            }
          } else {
            log_line(("steam_dl[" + std::to_string(app_id) +
                      "]: manifest request code failed: " + manifest_code_err)
                         .c_str());
            if (cm->last_has_eresult && cm->last_eresult == 15) {
              return fail_depot("Steam denied manifest access (eresult=15)");
            }
          }
        }

        // Tokens are per depot and per CDN host. They are often empty, but
        // requesting one also tells the cache this session is authorized.
        auto& cdn_tokens = download.tokens;
        for (size_t i = 0; i < cdn_hosts.size(); ++i) {
          std::string token, terr;
          pb_writer treq;
          treq.write_uint32(1, depot_id);
          treq.write_string(2, cdn_vhosts[i]);
          treq.write_uint32(3, app_id);
          std::vector<uint8_t> tresp;
          if (cm->unified_call("ContentServerDirectory.GetCDNAuthToken#1",
                               treq, &tresp, &terr)) {
            pb_reader tr{tresp.data(), tresp.size()};
            uint32_t f = 0, wt = 0;
            while (tr.next(&f, &wt)) {
              if (f == 1 && wt == 2) {
                const uint8_t* p = nullptr;
                size_t n = 0;
                if (tr.read_bytes(&p, &n)) token.assign((const char*)p, n);
              } else {
                tr.skip(wt);
              }
            }
          }
          cdn_tokens.push_back(token);
          std::string tstat = token.empty() ? "none" : "ok";
          if (token.empty() && !terr.empty()) tstat += " (" + terr + ")";
          log_line(("steam_dl[" + std::to_string(app_id) + "]: cdn token " +
                    cdn_vhosts[i] + " -> " + tstat)
                       .c_str());
        }

        log_line(("steam_dl[" + std::to_string(app_id) +
                  "]: manifest code " + (manifest_code ? "received" : "unavailable") +
                  " cdn=" + (cdn_hosts.empty() ? "none" : cdn_hosts[0])).c_str());

        log_line(("steam_dl[" + std::to_string(app_id) +
                  "]: depot=" + std::to_string(depot_id) +
                  " manifest=" + std::to_string(manifest_id) +
                  " size=" + std::to_string(depot.size) +
                  " main=" + main_exe_rel).c_str());
        // 7) Download + parse depot manifest
        set_item_state(true, 0.14f, "steam: downloading manifest for depot " + std::to_string(depot_id));
        std::vector<uint8_t> manifest_blob;
        std::string dl_err;
        for (size_t hi = 0; hi < cdn_hosts.size(); ++hi) {
          std::string url = "https://" + cdn_vhosts[hi] + "/depot/" +
                            std::to_string(depot_id) + "/manifest/" +
                            std::to_string(manifest_id) + "/5";
          if (manifest_code != 0) url += "/" + std::to_string(manifest_code);
          if (hi < cdn_tokens.size() && !cdn_tokens[hi].empty()) {
            url += "?token=" +
                   u16to8(uri_escape(u8to16(cdn_tokens[hi])));
          }
          if (depot_http.get(u8to16(url), &manifest_blob, &dl_err, steam_download_cancelled)) break;
          if (steam_download_cancelled()) return fail("Download cancelled");
          log_line(("steam_dl[" + std::to_string(app_id) + "]: manifest CDN try " +
                    cdn_hosts[hi] + " -> " + dl_err).c_str());
        }
        if (manifest_blob.empty()) {
          if (manifest_code == 0 && !manifest_code_err.empty()) {
            return fail_depot("manifest CDN failed (" + dl_err + "; " + manifest_code_err + ")");
          }
          return fail_depot("manifest CDN failed: " + dl_err);
        }

        std::string perr;
        if (!parse_manifest_blob(manifest_blob, download.key.data(), &download.files, &perr)) {
          return fail_depot("manifest parse failed: " + perr);
        }

        downloads.push_back(std::move(download));
      }
      if (downloads.empty()) return fail("Steam did not grant a usable game depot");

      // Index Windows paths once across all manifests. Only the winning
      // version of an overlapping path is downloaded and written.
      trt_steam_depot_layout owners;
      for (size_t d = 0; d < downloads.size(); ++d) {
        for (size_t f = 0; f < downloads[d].files.size(); ++f) {
          const auto& entry = downloads[d].files[f];
          if (!trt_steam_add_depot_path(owners, entry.filename,
                                       {d, f, (entry.flags & kDepotDirectory) != 0}))
            return fail("depot file/directory conflict: " + entry.filename);
        }
      }
      std::string conflict;
      if (!trt_steam_validate_depot_layout(owners, &conflict))
        return fail("depot file blocks a directory: " + conflict);

      uint64_t total_bytes = 0;
      for (const auto& entry : owners) {
        const auto& location = entry.second;
        auto& file = downloads[location.depot].files[location.file];
        if (file.flags & kDepotDirectory) continue;
        if (file.flags & kDepotSymlink)
          return fail("Windows depot contains an unsupported symbolic link: " + file.filename);
        if (!depot_file_has_complete_chunks(&file))
          return fail("incomplete manifest chunk list: " + file.filename);
        if (file.size > std::numeric_limits<uint64_t>::max() - total_bytes)
          return fail("combined depot sizes exceed the supported range");
        total_bytes += file.size;
      }
      if (!total_bytes) return fail("the combined depots contain no game files");

      if (steam_download_cancelled()) return fail("Download cancelled");
      {
        ULARGE_INTEGER avail_bytes{}, total_disk{}, free_disk{};
        if (GetDiskFreeSpaceExA(games_dir.c_str(), &avail_bytes, &total_disk, &free_disk) &&
            avail_bytes.QuadPart < total_bytes) {
          return fail("not enough free space on Xbox (need " +
                      format_bytes(total_bytes) + ", " +
                      format_bytes(avail_bytes.QuadPart) + " free)");
        }
      }
      std::string install_dir = games_dir + "\\" + sanitize_dirname(title);
      auto can_install_at = [app_id](const std::string& dir) {
        if (GetFileAttributesA(dir.c_str()) == INVALID_FILE_ATTRIBUTES) return true;
        uint32_t existing_id = 0;
        std::ifstream pending(dir + kSteamInstallPending);
        if (pending >> existing_id) return existing_id == app_id;
        std::ifstream existing(dir + "\\steam_appid.txt");
        return (existing >> existing_id) && existing_id == app_id;
      };
      if (!can_install_at(install_dir)) {
        install_dir += " [" + std::to_string(app_id) + "]";
        if (!can_install_at(install_dir)) return fail("Steam install directory already in use");
      }
      ensure_dir_recursive(install_dir + "\\.tiramisu");
      const std::string pending_path = install_dir + kSteamInstallPending;
      std::ofstream pending_file(pending_path, std::ios::trunc);
      pending_file << app_id << '\n';
      pending_file.close();
      if (!pending_file) return fail("could not mark Steam install in progress");

      size_t preferred_cdn = 0;
      uint64_t done_bytes = 0;
      auto next_progress_update = std::chrono::steady_clock::now();
      for (size_t depot_idx = 0; depot_idx < downloads.size(); ++depot_idx) {
        const auto& download = downloads[depot_idx];
        const uint32_t depot_id = download.id;
        const auto& cdn_tokens = download.tokens;
        auto fail_depot = [&](const std::string& msg) {
          fail("depot " + std::to_string(depot_id) + ": " + msg);
        };
        for (size_t file_idx = 0; file_idx < download.files.size(); ++file_idx) {
          if (steam_download_cancelled()) return fail("Download cancelled");
          const auto& f = download.files[file_idx];
          const auto& owner = owners.at(trt_steam_depot_path_key(f.filename));
          if (owner.depot != depot_idx || owner.file != file_idx) continue;
          if (f.flags & kDepotDirectory) {
            ensure_dir_recursive(install_dir + "\\" + f.filename);
            continue;
          }
          std::string fpath = install_dir + "\\" + f.filename;
          size_t sl = fpath.rfind('\\');
          if (sl != std::string::npos) ensure_dir_recursive(fpath.substr(0, sl));

          std::unique_ptr<FILE, decltype(&fclose)> file(fopen(fpath.c_str(), "wb"), fclose);
          if (!file) return fail_depot("cannot create file: " + f.filename);
          FILE* fp = file.get();

          for (const auto& ck : f.chunks) {
            if (steam_download_cancelled()) return fail("Download cancelled");
            char hex_sha[41];
            for (int i = 0; i < 20; ++i)
              snprintf(hex_sha + i * 2, 3, "%02x", ck.sha[i]);

            std::vector<uint8_t> enc_chunk;
            std::string cerr;
            bool got = false;
            const size_t nhosts = cdn_hosts.size();
            for (size_t off = 0; off < nhosts * 2 && !got; ++off) {
              const size_t hi = (preferred_cdn + off) % nhosts;
              std::string url = "https://" + cdn_vhosts[hi] + "/depot/" +
                                std::to_string(depot_id) + "/chunk/" + hex_sha;
              if (hi < cdn_tokens.size() && !cdn_tokens[hi].empty()) {
                url += "?token=" +
                       u16to8(uri_escape(u8to16(cdn_tokens[hi])));
              }
              if (depot_http.get(u8to16(url), &enc_chunk, &cerr, steam_download_cancelled)) {
                preferred_cdn = hi;
                got = true;
                break;
              }
              if (steam_download_cancelled()) return fail("Download cancelled");
              if (off + 1 == nhosts) Sleep(250);
            }
            if (!got) {
              return fail_depot("chunk CDN failed (" + std::string(hex_sha) + "): " +
                          cerr);
            }

            if (ck.cb_comp > 0 && enc_chunk.size() != ck.cb_comp) {
              return fail_depot("chunk size mismatch (" + std::string(hex_sha) +
                          "): got " + std::to_string(enc_chunk.size()) +
                          ", manifest says " + std::to_string(ck.cb_comp));
            }

            std::vector<uint8_t> comp_chunk;
            if (!bcrypt_aes256_decrypt_steam(enc_chunk.data(), enc_chunk.size(),
                                             download.key.data(), &comp_chunk)) {
              return fail_depot("chunk AES-256 decrypt failed");
            }

            std::vector<uint8_t> plain_chunk;
            std::string derr;
            if (!decompress_steam_payload(comp_chunk.data(), comp_chunk.size(),
                                          ck.cb_orig, &plain_chunk, &derr)) {
              return fail_depot("chunk decompress failed: " + derr);
            }

            // The manifest's `sha` is the CDN chunk ID, not a hash of the
            // plaintext. Steam's integrity contract is an Adler-32 of the
            // decompressed bytes plus the uncompressed length (DepotChunk).
            if (ck.cb_orig > 0 && plain_chunk.size() != ck.cb_orig) {
              return fail_depot("chunk decompressed to " +
                          std::to_string(plain_chunk.size()) +
                          " bytes, manifest says " +
                          std::to_string(ck.cb_orig));
            }
            if (ck.crc != 0 &&
                adler32_steam(plain_chunk.data(), plain_chunk.size()) != ck.crc) {
              return fail_depot("chunk Adler-32 mismatch (" + std::string(hex_sha) +
                          "): corrupt data or wrong depot key");
            }

            if (!plain_chunk.empty()) {
              if (ck.offset > f.size || plain_chunk.size() > f.size - ck.offset ||
                  _fseeki64(fp, static_cast<long long>(ck.offset), SEEK_SET) != 0 ||
                  fwrite(plain_chunk.data(), 1, plain_chunk.size(), fp) != plain_chunk.size()) {
                return fail_depot("could not write depot file: " + f.filename);
              }
              done_bytes += plain_chunk.size();
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= next_progress_update) {
              next_progress_update = now + std::chrono::milliseconds(100);
              const float pct = std::min(0.97f, 0.15f + 0.82f * (float(done_bytes) / total_bytes));
              set_item_state(true, pct, "downloading " + title + ": " +
                             format_bytes(done_bytes) + " / " + format_bytes(total_bytes));
            }
          }
          if (fclose(file.release()) != 0) return fail_depot("could not finish depot file: " + f.filename);
        }
      }

      if (steam_download_cancelled()) return fail("Download cancelled");
      // Synthesize before publishing the Steam install to the library.
      set_item_state(true, 0.98f,
                     "synthesizing Xbox engine profile for " + title + "…");
      std::ofstream appid_file(install_dir + "\\steam_appid.txt", std::ios::trunc);
      appid_file << app_id << '\n';
      appid_file.close();
      if (!appid_file) return fail("could not save steam_appid.txt");

      trt_engine_profile prof;
      const char* hint_exe =
          main_exe_rel.empty() ? nullptr : main_exe_rel.c_str();
      if (!trt_synthesize_engine(install_dir.c_str(), hint_exe, &prof)) {
        return fail("download contains no supported Windows game executable");
      }
      const auto installed_exe = owners.find(trt_steam_depot_path_key(prof.main_exe_rel));
      if (installed_exe == owners.end() || installed_exe->second.directory)
        return fail("selected executable is missing from the combined Steam depots");
      const std::string tdir = install_dir + "\\.tiramisu";
      CreateDirectoryA(tdir.c_str(), nullptr);
      std::ofstream launch_file(install_dir + kSteamLaunchExe, std::ios::trunc);
      launch_file << prof.main_exe_rel << '\n';
      std::string steam_exe;
      if (trt_steam_normalize_content_path(main_exe_rel, &steam_exe) &&
          trt_steam_depot_path_key(steam_exe) == trt_steam_depot_path_key(prof.main_exe_rel)) {
        std::string working_dir;
        if (content.working_dir == "." ||
            trt_steam_normalize_content_path(content.working_dir, &working_dir)) {
          launch_file << (working_dir.empty() ? "." : working_dir);
        }
        launch_file << '\n';
        for (char c : content.arguments)
          launch_file.put(c == '\r' || c == '\n' || c == '\0' ? ' ' : c);
        launch_file << '\n';
      }
      launch_file.close();
      if (!launch_file) {
        return fail("could not save the Steam launch executable");
      }
      trt_pc2xb_translate_file(prof.main_exe_abs.c_str(), (tdir + "\\xb").c_str());
      bool committed;
      {
        std::lock_guard<std::mutex> lock(g_mu);
        committed = !g_cancel_download && g_acct.signed_in && g_acct.steamid64 == sid &&
                    (DeleteFileA(pending_path.c_str()) != 0 ||
                     GetLastError() == ERROR_FILE_NOT_FOUND);
        g_install_committed = committed;
        if (committed) ++g_install_revision;
      }
      if (!committed) return fail("could not finalize the Steam install");
      set_item_state(false, 1.0f, "Ready to Play", true, install_dir);
      if (on_complete) {
        try { on_complete(); } catch (...) { log_line("steam: library refresh callback failed"); }
      }
    } catch (winrt::hresult_error const& e) {
      fail(u16to8(std::wstring(e.message().c_str())));
    } catch (...) {
      fail("unexpected error during Steam depot download");
    }
    }).detach();
  } catch (...) {
    set_item_state(false, 0.0f, "Could not start Steam download");
    finish_steam_download();
  }
}

steam_account_snapshot steam_client_account() {
  std::lock_guard<std::mutex> lk(g_mu);
  return g_acct;
}

static std::vector<steam_library_item> steam_items_locked() {
  auto items = g_items;
  for (auto& item : items) {
    if (item.app_id == g_active_download && !g_install_committed &&
        g_acct.steamid64 == g_active_download_account) {
      item.downloading = true;
      if (g_cancel_download) item.status_text = "Cancelling download";
    }
  }
  for (const auto& job : g_download_queue) {
    auto item = std::find_if(items.begin(), items.end(),
        [&job](const auto& entry) { return entry.app_id == job.app_id; });
    if (item != items.end()) {
      item->queued = true;
      item->status_text = "Queued";
    }
  }
  return items;
}

std::vector<steam_library_item> steam_client_items() {
  std::lock_guard<std::mutex> lock(g_mu);
  return steam_items_locked();
}

bool steam_client_try_dashboard_snapshot(steam_account_snapshot* account,
                                         steam_social_snapshot* social,
                                         uint64_t* library_revision,
                                         std::vector<steam_library_item>* changed_library) {
  std::unique_lock<std::mutex> lock(g_mu, std::try_to_lock);
  if (!lock.owns_lock()) return false;
  *account = g_acct;
  *social = g_acct.signed_in && g_social_generation == g_account_generation
      ? g_social : steam_social_snapshot{};
  if (*library_revision != g_library_revision) {
    *changed_library = steam_items_locked();
    *library_revision = g_library_revision;
  }
  return true;
}

namespace {

void populate_store_items_with_owned(const std::vector<steam_store_entry>& parsed,
                                     std::vector<steam_store_item>* out) {
  out->clear();
  const auto lib = steam_client_items();
  std::unordered_map<uint32_t, const steam_library_item*> owned_map;
  for (const auto& item : lib) owned_map[item.app_id] = &item;

  out->reserve(parsed.size());
  for (const auto& e : parsed) {
    steam_store_item si;
    si.app_id = e.app_id;
    si.title = e.title;
    si.price_str = e.price_str;
    si.windows = e.windows;
    si.controller_support = e.controller_support;
    si.discounted = e.discounted;
    si.discount_percent = e.discount_percent;
    si.original_price_str = e.original_price_str;
    si.short_description = e.short_description;
    si.genres = e.genres;
    auto found = owned_map.find(e.app_id);
    if (found != owned_map.end()) {
      const auto* owned = found->second;
      si.owned = true;
      si.installed = owned->installed;
      si.downloading = owned->downloading;
      si.queued = owned->queued;
      si.download_pct = owned->download_pct;
      si.status_text = owned->status_text;
    }
    out->push_back(std::move(si));
  }
}

}  // namespace

bool steam_client_search_store(const std::string& query,
                               std::vector<steam_store_item>* out,
                               std::string* err) {
  if (!out) return false;
  out->clear();
  std::string trimmed = query;
  while (!trimmed.empty() && std::isspace((unsigned char)trimmed.front()))
    trimmed.erase(trimmed.begin());
  while (!trimmed.empty() && std::isspace((unsigned char)trimmed.back()))
    trimmed.pop_back();
  if (trimmed.empty()) return true;

  ensure_winrt_mta();
  const std::string escaped = u16to8(uri_escape(u8to16(trimmed)));
  std::string resp, http_err;
  if (!http_get_text("https://store.steampowered.com/api/storesearch/?term=" +
                         escaped + "&l=english&cc=US",
                     &resp, &http_err)) {
    if (err) *err = http_err;
    return false;
  }

  std::vector<steam_store_entry> parsed;
  std::string parse_err;
  if (!parse_store_search_json(resp, &parsed, &parse_err)) {
    if (err) *err = parse_err.empty() ? "Steam store response error" : parse_err;
    return false;
  }

  // Fallback for direct numeric AppID lookups omitted by storesearch.
  const bool all_digits = std::all_of(trimmed.begin(), trimmed.end(),
                                      [](unsigned char c) { return std::isdigit(c); });
  if (parsed.empty() && all_digits) {
    const uint64_t appid_val = strtoull(trimmed.c_str(), nullptr, 10);
    if (appid_val > 0 && appid_val <= UINT32_MAX) {
      std::string ad_resp, ad_err;
      if (http_get_text("https://store.steampowered.com/api/appdetails?appids=" +
                            std::to_string(appid_val) + "&l=english&cc=US",
                        &ad_resp, &ad_err)) {
        steam_store_entry single;
        if (parse_store_appdetails_json(ad_resp, (uint32_t)appid_val, &single)) {
          parsed.push_back(std::move(single));
        }
      }
    }
  }

  populate_store_items_with_owned(parsed, out);
  return true;
}

bool steam_client_store_featured(int kind, std::vector<steam_store_item>& out,
                                 std::string& err) {
  out.clear();
  err.clear();
  if (kind < 0 || kind > 2) {
    err = "Invalid store category";
    return false;
  }

  static std::mutex s_feat_net_mu;
  static std::mutex s_feat_cache_mu;
  static bool s_feat_valid = false;
  static std::chrono::steady_clock::time_point s_feat_at{};
  static std::vector<steam_store_entry> s_feat_kinds[3];

  const auto now = std::chrono::steady_clock::now();
  {
    std::lock_guard<std::mutex> lk(s_feat_cache_mu);
    if (s_feat_valid && (now - s_feat_at) < std::chrono::minutes(10)) {
      populate_store_items_with_owned(s_feat_kinds[kind], &out);
      return true;
    }
  }

  std::lock_guard<std::mutex> net_lk(s_feat_net_mu);
  {
    std::lock_guard<std::mutex> lk(s_feat_cache_mu);
    const auto now2 = std::chrono::steady_clock::now();
    if (s_feat_valid && (now2 - s_feat_at) < std::chrono::minutes(10)) {
      populate_store_items_with_owned(s_feat_kinds[kind], &out);
      return true;
    }
  }

  ensure_winrt_mta();
  std::string resp, http_err;
  if (!http_get_text("https://store.steampowered.com/api/featuredcategories",
                     &resp, &http_err)) {
    err = http_err.empty() ? "Steam store request failed" : http_err;
    return false;
  }

  std::vector<steam_store_entry> parsed_kinds[3];
  std::string parse_err;
  if (!parse_store_featured_json(resp, parsed_kinds, &parse_err)) {
    err = parse_err.empty() ? "Steam store response error" : parse_err;
    return false;
  }

  {
    std::lock_guard<std::mutex> lk(s_feat_cache_mu);
    for (int i = 0; i < 3; ++i) s_feat_kinds[i] = std::move(parsed_kinds[i]);
    s_feat_at = std::chrono::steady_clock::now();
    s_feat_valid = true;
    populate_store_items_with_owned(s_feat_kinds[kind], &out);
  }
  return true;
}

bool steam_client_app_details(uint32_t app_id, steam_store_item& out,
                              std::string& err) {
  out = {};
  err.clear();
  if (app_id == 0) {
    err = "Invalid AppID";
    return false;
  }

  static std::mutex s_ad_mu;
  static std::unordered_map<uint32_t, steam_store_entry> s_ad_cache;

  steam_store_entry entry;
  bool cached = false;
  {
    std::lock_guard<std::mutex> lk(s_ad_mu);
    auto it = s_ad_cache.find(app_id);
    if (it != s_ad_cache.end()) {
      entry = it->second;
      cached = true;
    }
  }

  if (!cached) {
    ensure_winrt_mta();
    std::string ad_resp, ad_err;
    if (!http_get_text("https://store.steampowered.com/api/appdetails?appids=" +
                           std::to_string(app_id) + "&l=english&cc=US",
                       &ad_resp, &ad_err)) {
      err = ad_err.empty() ? "Steam appdetails request failed" : ad_err;
      return false;
    }
    if (!parse_store_appdetails_json(ad_resp, app_id, &entry)) {
      err = "Steam appdetails unavailable";
      return false;
    }
    std::lock_guard<std::mutex> lk(s_ad_mu);
    s_ad_cache[app_id] = entry;
  }

  std::vector<steam_store_item> tmp;
  populate_store_items_with_owned({entry}, &tmp);
  if (tmp.empty()) return false;
  out = std::move(tmp.front());
  return true;
}

} // namespace longan
