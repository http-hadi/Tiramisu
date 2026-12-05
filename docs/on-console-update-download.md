# On-console update downloads

Status: **implemented, not yet released.** The code is on master; the
0.2.29.0 version bump, packaging, console deployment and the end-to-end
test are still to do (see the release checklist at the bottom).

## What it does

Before this change, the update popup (shipped in 0.2.27.0) could only
show release notes and a QR code to the GitHub release page. The user
still had to download the .msix on a PC, open the Device Portal, and
upload it by hand.

Now the flow is:

1. The update popup appears as before when a newer release exists.
2. The popup has a **Download on this console** button. Pressing it
   makes Tiramisu download the new release's package (and its signing
   certificate) itself, over the same GitHub feed the check already
   uses, into `LocalState\update\<version>\`.
3. While downloading, the popup shows live progress. When the download
   finishes, the popup's QR code switches from the GitHub release page
   to a page Tiramisu serves itself on the LAN:
   `http://<console-ip>:9127/update`.
4. The user scans the QR with a phone, downloads the .msix (and .cer)
   from the console to the phone, then installs through the Device
   Portal from the same phone, following the steps printed on the page.

An Xbox app cannot install a package itself — the portal step is the
one part Xbox forces to stay. Everything before it (finding the right
file, downloading it, getting it onto the phone) is now handled by the
console. Games, saves and settings carry over on upgrade as before;
only an uninstall wipes them.

## Pieces

### Release assets (`src/host/update_check.h`, `src/host/update_check.cpp`)

- `release_asset` — one downloadable release attachment
  (name, `browser_download_url`, size).
- `release_info` now carries `assets`, filled by `parse_release_feed`.
- `parse_release_assets(json, out)` — extracts the feed's `assets`
  array. Entries without a name or download URL are skipped. Helpers:
  `json_extract_u64` (integer fields), `json_match_close`
  (string-aware bracket matching, so nested objects like each asset's
  `uploader` don't break the split).
- `select_update_assets(rel, edge_edition, package_out, cert_out)` —
  picks the files for the running edition, case-insensitive:
  - main: `Tiramisu.msix` + `dev.cer`
  - Edge-spoof: `Tiramisu-EdgeSpoof.msix` + `edge-dev.cer`
  A suffix fallback (`.msix` / `.cer`) still keeps the two editions
  apart. Returns true when a package was found; the cert is optional.
  **The release assets must keep these exact names** — the downloader
  depends on them.
- `update_check_latest_release(out)` — the newest release the
  background check has seen this run, whether or not the popup was
  shown for it. The check worker now stores every parsed release, not
  just the one it surfaces.
- `update_current_version()` — the running build's version string
  (wraps `telemetry_app_version()`; empty off-Windows).

### The downloader (same files)

- `update_download_init(local_state)` — sets the download root to
  `<local_state>\update` and **adopts** the newest package a previous
  run already downloaded, so `/update` keeps working after a relaunch.
- `update_set_edge_edition(bool)` — records which edition is running.
- `update_download_start(rel)` — background thread; streams the
  package to `<root>\<version>\<asset>.part` with the WinRT HTTP
  client (`ResponseHeadersRead` + `DataReader`, 1 MB chunks, progress
  counters), verifies the byte count against the feed's asset size,
  renames into place, then fetches the cert the same way. Failures land
  in an error state with a short reason and a log line
  (`update-download: failed ...` / `update-download: ready ...`).
- `update_download_get_status()` — state
  (`idle` / `downloading` / `ready` / `error`), bytes done/total,
  version, error text.
- `update_download_package_path()` / `update_download_cert_path()` /
  `update_download_package_name()` — the ready files (empty unless
  ready; cert empty when the release carried none).
- Off-Windows the start path reports failure instead of faking
  success, so the offline test gate can exercise the state machine.

### The phone page (`src/host/webxfer.cpp`)

- `send_file_download(...)` — streams an existing file as an
  attachment **without deleting it** (the existing zip sender deletes;
  the update package must survive repeat visits).
- `update_status_json()` — one JSON view of current version, latest
  version, whether it is newer, and the download state/progress.
- `update_page_html()` — the self-contained mobile page: status card
  (polls every 1.5 s), a "Download update on this console" button when
  a newer release exists, package/cert download buttons when ready,
  and the Device Portal install steps (the portal link is built from
  the page's own host, port 11443).
- Routes:
  - `GET /update` — the page
  - `GET /api/update/status` — the JSON above
  - `POST /api/update/download` — start the download from the phone
  - `GET /update/package` — the downloaded .msix
  - `GET /update/cert` — the downloaded .cer
- Like the rest of the webxfer UI, the page is LAN-only and
  unauthenticated; the files it serves are the public release files.

### The popup (`src/host/ui.h`, `src/host/ui.cpp`)

- New click type `ui_click_type::update_download`, and
  `ui_update_modal_select/selected` mirroring the telemetry popup.
- The modal now has two buttons — **Download on this console** and
  **Later** — with Left/Right (or mouse) selection, drawn like the
  telemetry popup's pair.
- While downloading, the button reads "Downloading..." and a status
  line shows the percentage. On failure the line offers a retry. When
  ready, the button reads **Done** and the QR code switches to the
  local `/update` page with the caption "Install from your phone".
- A download state left over from a *different* version is ignored by
  the popup (version must match the release being shown).

### Host wiring (`src/host/main.cpp`)

- `g_update_rel` keeps the release behind the popup so the download
  action can use its asset list.
- Click dispatch: `update_download` → `handle_update_download_click()`
  (starts the download; acts as Done/close once ready; no-op while
  downloading).
- Gamepad/keyboard handling for the modal now mirrors the telemetry
  popup: Left/Right chooses, A confirms, B closes. (Before, any of
  A/B simply dismissed it.)
- At boot, after LocalState is known: `update_download_init(...)` and
  the edition is detected from the package family name
  (`MicrosoftEdge` in the PFN = Edge-spoof build) and passed to
  `update_set_edge_edition(...)`.

### Tests (`tests/test_update_check.cpp`)

- New full-fat feed fixture with all four shipped assets (nested
  `uploader` objects, real field order, sizes, download URLs).
- New checks: asset extraction (including past the nested uploader),
  per-edition selection for both editions, no-asset releases, the
  legacy url-only asset entries being skipped, and the offline
  download state machine (idle → error paths, no fake success
  off-Windows). Suite result: **68 passed, 0 failed**.

## Release checklist (for when the release is cut)

1. Bump `package/AppxManifest.xml` to 0.2.29.0 **before** snapshotting
   the build trees (both editions).
2. Build + package main and EdgeSpoof as usual.
3. Deploy main to the console (stop the guest first; one package at a
   time; verify via the packages endpoint).
4. End-to-end test with a fake feed: serve a GitHub-shaped release
   JSON claiming v0.2.99.0 (asset URLs pointing at the real new .msix
   on the LAN), set it via `POST /api/settings`
   (`update_feed_url`), relaunch, and walk the whole flow — popup →
   Download on this console → progress → QR → phone page → portal
   install. Relaunch again and confirm the popup does not re-show for
   the same version. Restore the default feed URL afterwards.
5. Deploy the Edge package the same way.
6. Commit, tag v0.2.29.0, and publish the release with exactly these
   asset names: `Tiramisu.msix`, `dev.cer`, `Tiramisu-EdgeSpoof.msix`,
   `edge-dev.cer`.
