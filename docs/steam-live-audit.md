# Tiramisu Steam Integration — Live-Readiness Audit

Date: 2026-12-03
Scope: End-to-end static + protocol-level audit of Tiramisu's native Xbox UWP Steam stack (`src/host/steam_client.*`, `src/host/steam_install.*`, `src/trt/steam_library.*`, `src/trt/steam_auth.*`, `src/host/ui.cpp`, `src/host/main.cpp`, `src/host/webxfer.cpp`, `src/host/web_upload_page.h`, `src/trt/bridge_steam.cpp`).

## December 5 download follow-up

The downloader already requested a PICS access token when Steam marked an
app's metadata as protected. It read the response from field 2, which carries
denied package IDs. App access tokens arrive in field 3. Tiramisu now selects
the token for the requested App ID, keeps the full 64-bit value and retries
the app metadata request with it. Product-info parsing checks the App ID and
uses the documented VDF buffer field before selecting Windows depots.
[Steam protobuf schema](https://github.com/SteamDatabase/Protobufs/blob/master/steam/steammessages_clientserver_appinfo.proto)

The TV game detail now shows the download stage and leaves the last error
visible when the job ends. Expected failure messages distinguish an
unavailable response, an app metadata access denial and a failed retry from
an app whose metadata has no supported Windows depots.

The offline Steam suite passed all 95 checks across 10,661 runs in 30 seconds.
The new fixtures cover protected metadata, token selection, denied replies
and the handoff to the Windows depot planner. The UWP host linked and passed
its subsystem and export checks.

The signed-in console check is to retry the affected App ID, follow the
download in the game's Steam detail, and confirm `Ready to Play` after
installation. If it stops, the detail message and corresponding
`steam_dl[<appid>]` line identify the failing stage.

### Download worker and dashboard follow-up

Each installation reuses one WinRT HTTP client for Steam CDN manifests and
chunks. Headers and body reads have separate 30-second bounds. A stalled
request checks for cancellation every 100 ms and the worker stops before the
next retry. Byte progress is published at most ten times per second. The
installation still verifies depot permissions and validates file contents
before publishing the game. Switching Steam accounts drops the former
account's queued work and prevents it from marking an install complete for
the new account.

Local installation scans enumerate files off the Steam account lock. A scan
checks the account generation and local install revision before it publishes
results. A failed remote library refresh retains the last known library.
The dashboard keeps its last snapshot while the worker is busy.

The Steamworks guest fixture passed the existing startup checks and the new
library deduplication and account reset checks. The Steam authentication and
metadata suite passed again. On Series S, the signed `0.2.30.0` stability
preview returned Celeste (`504230`) from the live Steam Store in 0.68 seconds.
The response identified a Windows title and correctly reported that the
signed-out session had no entitlement or installation. A signed-in download,
cancel/retry, and reconnect remain open console checks.

## December 3 audit

Legend:
- **REAL**: Verified sound against Steam wire/protocol behavior, UWP AppContainer constraints, and error-surfacing rules.
- **SUSPECT**: Works in the happy path or cannot be fully proven without a signed-in console, or contains edge-case / error-reporting gaps.
- **BROKEN**: Defective in code and guaranteed to fail or silently malfunction on live Steam / console first-run.

---

## Summary Table

| # | Link | Verdict | Key Finding |
|---|------|---------|-------------|
| 1 | QR Sign-In (`BeginAuthSessionViaQR` -> `PollAuthSessionStatus` -> TV/Web QR) | **BROKEN** | Re-link blocked when `signed_in == true` (`steam_client.cpp:1730`); poll errors & `X-eresult` silently ignored for ~3.75 min (`1817-1821`); `sid == 0` not rejected (`1867`). |
| 2 | Token Persistence & Refresh (`steam.token`, `steam_client_init`, `GenerateAccessTokenForApp`) | **BROKEN** | `steam_client_init` background thread lacks `winrt::init_apartment` (`1693`); stale `steam_identity.json` without refresh token marks `signed_in = true` (`1680`); `main.cpp:3283` (`trt_steam_load_account`) immediately wipes `trt_steam_set_owned_appids` on UWP; non-atomic `steam.token` write (`213`). |
| 3 | WebAPI: Profile, Owned Games & Friends | **BROKEN** | `ISteamUser/GetPlayerSummaries/v2/` (`1432, 1536`) and `ISteamUser/GetFriendList/v1/` (`1518`) require a WebAPI `key=` and return `HTTP 400 Required parameter 'key' is missing` (verified live); `GetOwnedGames` failures are silently overwritten by `"signed in ... (0 titles)"` (`1602`). |
| 4 | Store & Library Search | **BROKEN** | Library-only substring filter in JS (`web_upload_page.h:441`); no Steam Store catalog search endpoint or UI exists yet (addressed in Phase 3). |
| 5 | CM Discovery & WebSocket Connect (`GetCMListForConnect` -> `wss://.../cmsocket/`) | **SUSPECT** | Endpoint discovery (`serverlist[i].endpoint`) works live (40 `websockets` endpoints). `cm_session::connect` reuses one `cm_session` across host retries, risking stale `Closed` callbacks killing the active connection (`2044-2052`). |
| 6 | CM Logon & Framing (`ClientHello`, `ClientLogon`, `EMsgMulti`, `send_proto`) | **BROKEN** | `CMsgProtoBufHeader.client_sessionid` (field 2, `int32`) is truncated to `uint32` on read (`1069`) and re-encoded via `write_uint32` (`945`), stripping the upper 32 sign-extension bits whenever `session_id < 0` (~50% of live Steam CM sessions; confirmed live CM sends negative `int32` session IDs). Also ignores non-protobuf `EMsg 5500` (`ClientServerUnavailable`) and doesn't fall back to next CM on `TryAnotherCM`. |
| 7 | CM Unified Service Calls (`ServiceMethodCallFromClient` 151 -> `ServiceMethodResponse` 147) | **BROKEN** | `unified_call` (`1017-1047`) tries to unwrap `EMsg 147` as `CMsgClientServiceMethodLegacyResponse` (`f==1 && wt==2` = `method_name`). Real `EMsg 147` carries `target_job_name` in the header (field 12) and the raw response directly in the body (confirmed live). Any response with a string at field 1 — specifically `CContentServerDirectory_GetCDNAuthToken_Response.token` (field 1) — is skipped and discarded as missing! Also ignores header `eresult` (field 13) and `jobid_target` (field 11). |
| 8 | PICS AppInfo & Depot Selection (`ClientPICSProductInfoRequest` -> `trt_steam_parse_app_content`) | **BROKEN** | `trt_steam_parse_app_content` (`steam_library.cpp:356`) filters `depot.id == 228980/228990` but **does not filter `depot.source_app == 228980`** (Steamworks Common Redistributables, e.g., `229005`, `229012` present in real VDFs like Celeste `504230` and Stardew Valley `413150`). Downloading those either fails depot key (`eresult=15`) or pulls unusable `_CommonRedist` installers. `fetch_appinfo` also omits `CMsgClientPICSAccessTokenRequest` (8905) when `missing_token=true`. |
| 9 | Depot Decryption Key (`ClientGetDepotDecryptionKey`) | **SUSPECT** | Protobuf fields (`1=depot_id`, `2=app_id`; resp `1=eresult`, `2=depot_id`, `3=key`) match schema; fails visibly on unowned titles (`eresult=15`). For shared non-228980 depots (`depotfromapp`), falls back only on `optional_dlc`, not `source_app`. |
| 10 | Manifest Request Code, CDN Auth Token & Manifest Download | **SUSPECT** | Request fields for `GetManifestRequestCode#1` and `GetCDNAuthToken#1` match schema (`manifest_code` field 1 varint, `token` field 1 string — once `unified_call` is fixed). However, if `GetManifestRequestCode#1` fails (`eresult=15`), the error is logged and replaced with a generic CDN `HTTP 401` (`2314-2379`). |
| 11 | CDN Server Selection & Chunk URLs (`GetServersForSteamPipe`) | **SUSPECT** | `GetServersForSteamPipe` (`2182-2195`) ignores `https_support == "unavailable"`, `allowed_app_ids`, and `type == "OpenCache"`, takes only 4 servers (including ISP-gated `edge.steam-dns.top.comcast.net`), and retries failing host `[0]` on every chunk without rotating (`2475`). No pre-download free-space check (`GetDiskFreeSpaceExA`). |
| 12 | Manifest Parse, Decrypt & Decompress (AES-256 / PK / VSZa / VZa LZMA1 / Adler-32) | **REAL** | `parse_manifest_blob` container magics (`0x71F617D0`, `0x1F4812BE`, `0x32C415AB`) and field IDs match `content_manifest.proto`. `bcrypt_aes256_decrypt_steam` matches Steam ECB-IV + CBC-PKCS7. `VSZa` (`ZSTD_decompress`), `PK` (`miniz`), `VZa` (`lzma1_decode_raw`), and zero-seed `adler32_steam` match SteamKit2. |
| 13 | Install Layout -> `inspect_steam_install` -> Shelf -> Launch | **REAL** | `.tiramisu/steam-install-pending` hides incomplete installs from shelf; `steam_appid.txt` + `trt_synthesize_engine` + `.tiramisu/steam-launch-exe.txt` + `trt_pc2xb_translate_file` match `inspect_steam_install`, `game_library.cpp`, `main.cpp` launch, and `bridge_steam.cpp` (`trt_steam_set_appid`, `trt_steam_set_identity`, `trt_steam_set_owned_appids` once `main.cpp:3283` wipe is fixed). Note: AppID `480` (Spacewar) is intentionally rejected by `trt_steam_read_appid` as a legacy placeholder. |

---

## Detailed Findings by Link

### 1. QR Sign-In (`src/host/steam_client.cpp:1726-1899`, `ui.cpp:1815-1863`, `main.cpp:4160-4163, 4576`)
- **HTTP Protobuf transport (`steam_client.cpp:292-327`)**: Live probe against `https://api.steampowered.com/IAuthenticationService/BeginAuthSessionViaQR/v1/` confirmed Steam accepts `POST application/x-www-form-urlencoded` with `input_protobuf_encoded=<base64>` and returns binary `application/octet-stream` (`X-eresult: 1`) matching `CAuthentication_BeginAuthSessionViaQR_Response` (`1=client_id`, `2=challenge_url`, `3=request_id`, `4=interval` float). Appending `?format=protobuf_raw` makes the response format explicit, and reading `X-eresult` surfaces Steam-side auth errors immediately.
- **BROKEN — Re-link blocked (`steam_client.cpp:1730`)**: `if (g_acct.busy || g_acct.signed_in) return;` prevents `"Re-Link Steam QR Code"` (UI button `ui.cpp:1859`, Y button `main.cpp:4162`, web button `web_upload_page.h:110`) from doing anything once `g_acct.signed_in` is true, while `main.cpp:4163` shows a toast `"Generating Steam Mobile QR code…"`.
- **BROKEN — Silent poll failure loop (`steam_client.cpp:1817-1821`)**: Any `PollAuthSessionStatus` HTTP/network error or expired challenge (`X-eresult: 42` / `15` / `8`) executes `continue;` for all 45 iterations (~225s) before falsely reporting `"Steam QR expired"`.
- **SUSPECT — Empty SteamID on token (`steam_client.cpp:1852-1867`)**: If `extract_steamid_from_jwt` returns `0`, `signed_in` stays `false` while `status_line` claims `"Signed in — loading your Steam library…"` and `fetch_remote_account_data` queries `steamid=0`. Also `if (g_acct.persona.empty())` leaves a previous account's persona on account switch.

### 2. Token Persistence & Refresh (`steam_client.cpp:193-227, 1385-1425, 1612-1695`, `main.cpp:3282-3283`)
- **BROKEN — Missing WinRT apartment (`steam_client.cpp:1693`)**: On startup with cached `steam.token`, `steam_client_init` spawns `std::thread([] { fetch_remote_account_data(nullptr); })` without calling `winrt::init_apartment(winrt::apartment_type::multi_threaded)`. `HttpClient` instantiation on an uninitialized thread throws `CO_E_NOTINITIALIZED`.
- **BROKEN — Stale identity without refresh token (`steam_client.cpp:1665-1691`)**: If `steam_identity.json` exists without a valid `refresh_token` in `steam.token`, `g_acct.signed_in` becomes `true`, `fetch_remote_account_data` cannot refresh `access_token`, and `steam_client_download_app` fails with no explanation (`g_refresh_token.empty()`).
- **BROKEN — Owned AppIDs wiped at boot (`main.cpp:3282-3283`, `bridge_steam.cpp:463-495`)**: `steam_client_init` populates `trt_steam_set_owned_appids` with ready local Steam games, then the very next line (`trt_steam_load_account`) runs `trt_steam_library_scan` under `#ifndef TIRAMISU_UWP_HOST` and overwrites `trt_steam_set_owned_appids` with 0 entries.
- **SUSPECT — Non-atomic token write (`steam_client.cpp:213-217`)**: Direct `fopen(..., "wb")` + `fwrite` without temp+replace risks truncating `steam.token` on power loss or crash.

### 3. WebAPI: Profile, Owned Games & Friends (`steam_client.cpp:1427-1608`)
- **BROKEN — Missing API key on `ISteamUser` endpoints (`steam_client.cpp:1432, 1518, 1536`)**: Live HTTP requests to `ISteamUser/GetPlayerSummaries/v2/` and `ISteamUser/GetFriendList/v1/` with `access_token=...` and no `key=` return `HTTP 400 Bad Request: Required parameter 'key' is missing`. By contrast, `ISteamUserOAuth/GetUserSummaries/v1/`, `ISteamUserOAuth/GetFriendList/v1/`, and `IPlayerService/GetPlayerLinkDetails/v1/` accept `access_token=` without `key=` (confirmed returning `401 Unauthorized` on dummy token rather than `400`).
- **BROKEN — Silent `GetOwnedGames` failure (`steam_client.cpp:1463-1512, 1602-1605`)**: If `GetOwnedGames` fails (HTTP error, expired/revoked token where `GenerateAccessTokenForApp` also fails, or JSON error), `fetched_items` stays empty and `g_acct.status_line` is overwritten with `"steam: signed in as <persona> (N titles)"`, hiding the real error.
- **SUSPECT — Active download flag during refresh (`steam_client.cpp:1587-1598`)**: `fetch_remote_account_data` preserves `download_pct` and `status_text` for `g_active_download` but doesn't copy `downloading`/`queued` before/after `scan_installed_into_items`.

### 4. Store & Library Search (`web_upload_page.h:115-117, 440-444`, `ui.cpp`)
- **BROKEN / MISSING**: `web_upload_page.h` only filters `steamLibrary` in client-side JS; there is no `/api/steam/search` endpoint or Steam Store catalog search. Fixed in Phase 3 via `https://store.steampowered.com/api/storesearch/` (public, no account needed), keeping owned (Install) and unowned (store info only, buy on Steam) strictly separated.

### 5. CM Discovery & WebSocket Connect (`steam_client.cpp:882-937, 2016-2053`)
- **REAL (Discovery)**: Live probe of `ISteamDirectory/GetCMListForConnect/v1/?cmtype=websockets&cellid=0` returned 40 `websockets` hosts (`cmp1-iad1.steamserver.net:27018`, `cmp2-iad1.steamserver.net:443`, etc.). Live WSS TLS handshake succeeded (`HTTP 101 Switching Protocols`).
- **SUSPECT (Retry Lifecycle)**: `cm_session::connect` reuses one `std::shared_ptr<cm_session>` across `cm_hosts` attempts (`2044-2052`). A late `Closed` event from an earlier failed `MessageWebSocket` can set `self->closed = true` on the active session.

### 6. CM Logon & Protobuf Framing (`steam_client.cpp:939-1126, 2055-2094`)
- **BROKEN — Negative `client_sessionid` truncation (`steam_client.cpp:945, 1066-1070`)**: Live Steam CM returned `client_sessionid = 18446744071627962796` (`-2081588948` as signed `int32` sign-extended to 64-bit varint). `cm_session::dispatch_pkt` truncates it to `uint32_t` and `send_proto` re-encodes it with `write_uint32`, losing the upper 32 `0xFFFFFFFF` bits on ~50% of sessions.
- **BROKEN — Non-protobuf `EMsg 5500` & CM failover (`steam_client.cpp:1054-1057, 2047-2093`)**: Live CM can send non-protobuf `EMsg 5500` (`ClientServerUnavailable`, no `0x80000000` bit). `dispatch_pkt` parses bytes 4..7 as `hlen` (`0xFF000224 > pkt.size()`), drops it, and stalls 12s to `"Steam CM logon timeout"`. `ClientLogOnResponse` also fails immediately on `eresult=6` (`TryAnotherCM`) / `20` (`ServiceUnavailable`) instead of trying the remaining `cm_hosts`.
- **SUSPECT — Empty `acct_name` (`steam_client.cpp:2066`)**: If `steam.token` lacked `account_name`, `ClientLogon` sends empty `account_name`. Should fail visibly with re-link prompt before connecting.

### 7. CM Unified Service Calls (`steam_client.cpp:1002-1049`)
- **BROKEN — Response unwrapping corrupts `GetCDNAuthToken#1` (`steam_client.cpp:1017-1047`)**: Live `EMsg 151` (`ServiceMethodCallFromClient`) -> `EMsg 147` (`ServiceMethodResponse`) puts `target_job_name` (12), `jobid_target` (11), and `eresult` (13) in `CMsgProtoBufHeader`, and puts the raw protobuf response directly in the body (verified live). `unified_call` tries to unwrap `CMsgClientServiceMethodLegacyResponse` (`f == 1 && wt == 2` = `method_name`) and skips field 1 bytes — which destroys `CContentServerDirectory_GetCDNAuthToken_Response.token` (field 1, wire type 2) whenever a real token is returned! It also fails to check `jobid_target` and header `eresult != 1`.

### 8. PICS AppInfo & Depot Selection (`steam_client.cpp:2098-2166`, `src/trt/steam_library.cpp:336-408`)
- **BROKEN — Shared `228980` redistributable depots (`steam_library.cpp:356`)**: Live PICS VDFs for Celeste (`504230`) and Stardew Valley (`413150`) include shared depots `229002`/`229005`/`229012` with `"depotfromapp" "228980"` (Steamworks Common Redistributables) and no `dlcappid`. Because `steam_library.cpp:356` only filters `depot.id == 228980/228990` and not `depot.source_app == 228980`, downloads fail on depot key (`eresult=15`) or download hundreds of MB of unused redistributable installers.
- **SUSPECT — PICS access token (`steam_client.cpp:2098-2159`)**: `fetch_appinfo` does not request `CMsgClientPICSAccessTokenRequest` (8905) when `AppInfo.missing_token == true` (field 3).

### 9. Depot Decryption Key (`steam_client.cpp:2213-2263`)
- **SUSPECT**: `CMsgClientGetDepotDecryptionKey` (`5438`/`5439`) fields match schema (`1=depot_id, 2=app_id` -> `1=eresult, 2=depot_id, 3=key`). For valid non-228980 shared depots (`depot.source_app != 0`), trying `depot.source_app` as fallback if `app_id` returns `15`/`24` improves compatibility.

### 10. Manifest Request Code, CDN Auth Token & Manifest Download (`steam_client.cpp:2285-2386`)
- **SUSPECT**: `ContentServerDirectory.GetManifestRequestCode#1` fields (`1=app_id, 2=depot_id, 3=manifest_id`; `app_branch` omitted for public) and URL (`/depot/<id>/manifest/<gid>/5[/<code>][?token=...]`) match SteamPipe. However, when `GetManifestRequestCode#1` fails (`eresult=15` AccessDenied), `steam_client.cpp:2314` swallows the error and hits CDN with `manifest_code=0`, turning an ownership/license error into `"manifest CDN failed: HTTP 401"`.

### 11. CDN Server Selection & Chunk Download (`steam_client.cpp:2170-2203, 2466-2540`)
- **SUSPECT**: `GetServersForSteamPipe` currently includes `https_support == "unavailable"`, ignores `allowed_app_ids`, includes `OpenCache`, and stops at 4 hosts (live list puts ISP-specific `edge.steam-dns.top.comcast.net` first). Chunk download (`2475`) retries failing CDN host `[0]` on every single chunk instead of promoting the working host. No free disk space check via `GetDiskFreeSpaceExA` before downloading.

### 12. Manifest Parsing, AES-256 & Decompression (`steam_client.cpp:469-875, 1167-1295`)
- **REAL**:
  - `parse_manifest_blob`: handles optional PK zip wrapper, scans `0x71F617D0` (`ContentManifestPayload`), `0x1F4812BE` (`ContentManifestMetadata`, field 4 `filenames_encrypted`), `0x32C415AB` (`ContentManifestSignature`), decrypts filenames if encrypted, normalizes paths and blocks `.tiramisu` traversal.
  - `bcrypt_aes256_decrypt_steam`: AES-256-ECB decrypts 16-byte IV, AES-256-CBC (PKCS#7 `BCRYPT_BLOCK_PADDING`) decrypts payload (`bcrypt.lib` is UWP-allowed and linked).
  - `decompress_steam_payload`: `VSZa` strips 8-byte header + 15-byte `zsv` footer and calls `ZSTD_decompress`; `PK` extracts via `miniz`; `VZa` strips 12-byte header + 10-byte `zv` footer and calls `lzma1_decode_raw`; verifies decompressed size and zero-seed `adler32_steam`.

### 13. Install Layout, Shelf Visibility & Launch (`steam_client.cpp:2421-2597`, `steam_install.cpp`, `game_library.cpp:348-514`, `main.cpp:1755, 1849, 2800-2837, 4349-4447`)
- **REAL**:
  - Pre-writes `.tiramisu\steam-install-pending` so `inspect_steam_install` reports `incomplete` and `game_library.cpp:349` excludes partial installs from the shelf.
  - Writes `steam_appid.txt`, runs `trt_synthesize_engine` with `main_exe_rel` hint, writes `.tiramisu\steam-launch-exe.txt` (exe, workingdir, args), translates via `trt_pc2xb_translate_file`, atomically deletes `steam-install-pending`, triggers `g_steam_needs_rescan` -> `rescan_games()` + `steam_client_rescan_local()`.
  - Launch path sets `trt_steam_set_appid`, `cwd`, and `steam_args`, and `bridge_steam.cpp` receives real `steamid64`, `persona`, `owned_appids`, and `friends`.
  - Caveat: `trt_steam_read_appid` intentionally ignores `480` (Spacewar placeholder), so live tests must use a real owned non-480 Steam game.

---

## Phase 2 & 3 Remediation Summary (Applied)

| Audit Link | Fix Applied | Anchor |
|---|---|---|
| 1 (QR Sign-In) | Allow `steam_client_begin_qr` when already `signed_in`; append `?format=protobuf_raw` + parse `X-eresult` in `http_post_protobuf_steam`; abort poll after explicit auth `X-eresult` failures (`8`/`15`/`42`/`48`/`50`/`84`) or >= 5 consecutive poll errors; reject `sid == 0`; set `g_acct.persona = aname`. | `src/host/steam_client.cpp:250, 1341-1535` |
| 2 (Persistence & Refresh) | Atomic `save_credentials` (`steam.token.tmp` + `MoveFileExA`); `steam_client_init` requires `!g_refresh_token.empty()` for `signed_in = true`; call `ensure_winrt_mta()` in `steam_client_init` & `fetch_remote_account_data`; remove redundant UWP-host `trt_steam_load_account` call that wiped `trt_steam_set_owned_appids`. | `src/host/steam_client.cpp:146, 825, 1209, 1293`, `src/host/main.cpp:3282` |
| 3 (WebAPI Profile/Games/Friends) | Proactive JWT expiry check + `GenerateAccessTokenForApp` refresh; migrate from API-key-gated `ISteamUser` endpoints to OAuth endpoints (`ISteamUserOAuth/GetUserSummaries/v1`, `ISteamUserOAuth/GetFriendList/v1`, `IPlayerService/GetPlayerLinkDetails/v1`, XML persona fallback); surface `GetOwnedGames`/refresh failures in `g_acct.status_line`. | `src/host/steam_protocol.h:310`, `src/host/steam_client.cpp:863-1170` |
| 4 (Store & Library Search) | Add `steam_client_search_store` calling Steam's public `storesearch` + `appdetails` endpoints (`src/host/steam_protocol.h:1020, 1142`), expose `GET /api/steam/search`, and integrate owned (`Install` / `Cancel` / `Installed`) vs unowned (`Buy on Steam` pill + price/platform/controller metadata) results into `#steamsearch`. | `src/host/steam_client.h:65, 85`, `src/host/steam_client.cpp:2388`, `src/host/webxfer.cpp:2385`, `src/host/web_upload_page.h:115, 440-468` |
| 5-7 (CM Session, Framing & Unified Calls) | Fresh `cm_session` per candidate CM host; CM protocol `65580`; handle negative `int32` `client_sessionid` as 64-bit sign-extended varint (`write_int32`); handle non-protobuf `EMsg 5500` (`ClientServerUnavailable`); failover across `cm_hosts` on transient `eresult` (`3`/`6`/`10`/`20`); unwrap `EMsg 147` (`ServiceMethodResponse`) raw body without stripping string field 1 and check header `eresult`/`jobid_target`; require non-empty `acct_name`. | `src/host/steam_protocol.h:466, 520`, `src/host/steam_client.cpp:538, 676, 1660, 1712-1768` |
| 8-11 (PICS, Keys, CDN, Disk Check) | Filter `depot.source_app == 228980 || depot.source_app == 228990`; handle PICS `missing_token` via `8905`/`8906`; fallback decryption key via `depot.source_app` on `15`/`24`; surface `GetManifestRequestCode#1` errors instead of masking as HTTP 401; filter CDN servers via `select_cdn_servers`; pre-download free space check via `GetDiskFreeSpaceExA`; rotate working CDN host and retry chunks cleanly. | `src/trt/steam_library.cpp:356`, `src/host/steam_protocol.h:812`, `src/host/steam_client.cpp:1829, 1882, 2032, 2065, 2162` |

---

## Phase 4 — Offline Build & Verification

- **UWP Host Build (`SKIP_GATE=1 TRT_JOBS=2 bash tools/build-host.sh`)**: exit 0 (`out/layout/tiramisu.exe`, Subsystem 2, DllCharacteristics `00009160`).
- **`test_steam_auth`** (including 12 new checks for `228980` filtering, protobuf negative `session_id` / `EMsg 5500` / `EMsg 147` / JWT, manifest parsing / encrypted filenames / `.tiramisu` block / zero-seed `adler32_steam`, CDN filtering, `storesearch` & `appdetails` JSON): **88 PASS, 0 failures** (`-Wall -Wextra -Werror`).
- **`test_steam` (`tests/out/guest_steam.exe`)**: **9 PASS, 0 failures** (`RESULT: ALL PASS`).
- **`test_mf_steam_impl`**: **117 passed, 0 failed**.
- **`test_engine_synthesizer`**: **273 checks passed, 0 failed** (`ALL ENGINE SYNTHESIZER CHECKS PASSED CLEANLY`).
- **`test_telemetry`**: **61 checks, 0 failed**.
- **`test_webxfer`**: **104 passed, 0 failed**.

---

## Xbox dashboard update

The Steam sidebar has native Search, Friends, and Notifications panels. Search
supports keyboard entry and a controller-accessible on-screen keyboard. It
queries the Steam Store on a background worker and uses the existing title
details and install actions. A Series S search for Portal 2 returned live Store
results.

The linked account's CM connection supplies the friends roster, presence,
friend requests, and direct-message notifications. The dashboard and in-game
overlay display notification summaries without logging chat content. Steam
rejected the saved console session with EResult 15. A new Steam Mobile QR sign-in
is needed to verify the live roster and incoming delivery on that console.

## Phase 5 — Live Console Verification Script

Prerequisites before running on hardware:
- Xbox Series X/S booted into Developer Mode, reachable over LAN with Dev Mode credentials (`DP_HOST`, `DP_PASS`, optional `DP_USER`).
- Console connected to the internet; Steam Mobile app ready on phone.
- Pick a **small owned, DRM-free (no SteamStub `.bind`/Denuvo), non-`480`** Windows Steam game in the library (e.g. a small 50–300 MB indie title).

### Step 1 — Package & Deploy Build
1. Build UWP host & pack MSIX on Linux:
   ```bash
   SKIP_GATE=1 TRT_JOBS=2 bash tools/build-host.sh
   bash tools/pack.sh
   ```
2. Install onto Xbox via Device Portal (`tools/deploy.sh`):
   ```bash
   DP_HOST=<console-ip> DP_PASS=<portal-pass> bash tools/deploy.sh install out/Tiramisu.msix out/dev.cer
   ```
   Wait for `INSTALL OK`.
3. Launch Tiramisu on the console via Dev Home or `tools/deploy.sh launch <FAMILY!App> <FULLNAME>`, then open the LAN web dashboard (`http://<console-ip>:9127`) in a browser to inspect live logs via `GET /api/logs` (backs `LocalState\tiramisu.log`).

### Step 2 — Navigate to Steam Tab & QR Sign-In
1. On TV UI, switch to the **Steam** tab. If you have no cached token yet, confirm status shows `"Sign in with Steam QR to view your library"`; press **Y** (`Sign in with Steam Mobile QR`) or click `Sign in with Steam Mobile QR` in `#steam` on `http://<console-ip>:9127`.
2. Scan the QR code (`s.team/...`) with the Steam Mobile App and approve sign-in.
   - **Watch logs (`tiramisu.log` / `/api/logs`)**:
     - Expected success: `"steam: signed in as <acct> (<steamid>)"` followed by library populated (status line updates from `"Loading Steam library…"` to persona + title count).
     - Watch for failure indicators:
       - `steam: BeginAuthSessionViaQR failed: ...` -> UWP HTTP/TLS or DNS reachability failure to `api.steampowered.com`, or Steam returned non-1 `X-eresult`.
       - `steam: QR token missing SteamID subject` -> unexpected JWT payload from `PollAuthSessionStatus`.
       - Poll aborted quickly (no 225s hang): confirms explicit `X-eresult` (`42`/`15`/`8`) or network error handling surfaced immediately.

### Step 3 — Verify Library Load, Token Refresh & Store Search
1. On the TV Steam tab, confirm your owned Steam games populate, online friends (if any) display without HTTP 400 errors, and library counts look right.
   - **Watch logs**:
     - Absence of `steam: GetOwnedGames failed (...)` and `steam: GetFriendList failed (...)`.
     - Noticeable failure indicator if profile/games break: `steam: GenerateAccessTokenForApp failed: ...` or `steam: GenerateAccessTokenForApp denied (...)`, which now surfaces visibly in the Steam tab status line instead of `"0 titles"`.
2. In the LAN web dashboard (`http://<console-ip>:9127` -> Steam section), search for:
   - An **owned** game title -> confirm it renders with `"Download to Xbox"` (or `"Installed"`).
   - An **unowned** Steam game title (e.g., `"Hades"`) -> confirm it appears under `Steam Store Catalog (not in library — buy on Steam)` with price/Windows/controller metadata and a `"Buy on Steam"` pill (no install button and no purchase flow).
3. Reboot/relaunch Tiramisu once after QR sign-in (before or after download) and confirm sign-in persists from `LocalState\steam.token` and refreshes without re-scanning QR (`steam: refreshed access_token via protobuf GenerateAccessTokenForApp` if access JWT expired).

### Step 4 — Download a Small Owned Game
1. Select the small owned game on TV (press **A** -> `Install on Xbox`) or click `Download to Xbox` in the web dashboard.
2. Observe status transitions on UI & logs (`steam_dl[<appid>]: ...`):
   - `steam: connecting to CM servers…`
   - `steam: fetching Windows depot list…`
   - `downloading <title>: X MB / Y MB`
   - `synthesizing Xbox engine profile for <title>…`
   - `Ready to Play`
   - **Watch logs & failure indicators**:
     - `steam_dl[<appid>]: GetCMListForConnect failed: ...` -> HTTPS `api.steampowered.com` blocked/offline.
     - `steam_dl[<appid>]: CM connect <host> -> ...` or `CM unavailable on <host>` -> WSS connect / `EMsg 5500`; failover should automatically continue through the remaining `cm_hosts`.
     - `steam_dl[<appid>]: <host> -> Steam CM logon denied (eresult=...)` -> `refresh_token` rejected by CM (`eresult=5` invalid password/token -> re-link QR).
     - `steam_dl[<appid>]: ...` showing `Steam manifest code denied (eresult=15)` or depot key `eresult=15` -> account does not own that depot/branch or token mismatch (expected on unowned content).
     - `chunk Adler-32 mismatch ...: corrupt data or wrong depot key` -> depot decryption/decompression mismatch.
     - Verify NO `_CommonRedist` / depot `228980` download errors occur for titles referencing `depotfromapp=228980`.

### Step 5 — Verify Install Layout, Shelf Visibility & Launch
1. Once status reaches `Ready to Play` (`g_steam_needs_rescan` fires automatically):
   - Confirm TV UI changes action pill to **`▶  Launch on Xbox`** (`installed = true`).
   - Confirm the game appears as launchable on the main **Games Shelf** (no `.tiramisu\steam-install-pending` remaining, `.tiramisu\steam-launch-exe.txt` + `steam_appid.txt` present).
2. Press **A** on the game from either the Steam tab (`Launch on Xbox`) or the main Shelf.
3. Confirm the guest launches cleanly with Steam identity/ownership bound:
   - Watch host/guest logs for `steam_api64` init / `GetSteamID` / `BIsSubscribedApp` reflecting the signed-in `steamid64` and real owned AppIDs (non-0 count).
   - If testing a DRM-protected title (expected behavior per no-DRM-bypass rule), verify it fails visibly in logs/UI rather than bypassing protection.

