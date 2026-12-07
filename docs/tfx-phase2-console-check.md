# TFX Phase 2 — Console Verification Procedure

Status: **Pending console execution** (run after the Phase 2 build — Dispatch A depth + HUD, Dispatch B camera pan — is deployed via the Device Portal).

This document is an execution procedure and acceptance checklist only; no console numbers are claimed here.

## How console verification works now (Ben, 2026-12-07)

- **:9127 is NOT a blocker and is never fixed or chased.** Do not ask Ben to fix it. The app's own `:9127` HTTP API is not part of this procedure.
- **Deploy through the Device Portal** install path (`tools/deploy.sh install <msix> <cer>` — the install terminates the app cleanly as part of deployment; that is the sanctioned upgrade path, never a force-kill).
- **Verify remotely via the portal file endpoint** (`LocalState\tiramisu.log`) and **portal screenshots** (`tools/deploy.sh screenshot`).
- **Configure per-game settings via `<LocalState>\profiles\title-<hash>\tiramisu.profile.ini`** through the Device Portal file endpoint (no API PUT).
- **Launching a game and remote input need Ben on the TV** — Ben launches the title, navigates to the Run & Gun scroll stage, pans the camera, and verifies visual smoothness/input feel on the TV.

## Goal

Close the console half of the TFX Phase 2 gate (depth disocclusion, HUD compositing, and whole-screen camera-pan compensation) on a real Xbox Dev Mode unit using **Cuphead** (and a 3D depth-buffered title when validating depth active vs. 2D fallback):

1. Confirm **depth-buffer classification & logging** in `LocalState\tiramisu.log` (`tfx: FG depth disocclusion active (...)` when a valid DSV is bound, or honest `tfx: no depth view identified -> falling back to flow-only disocclusion` if Cuphead uses depthless 2D layers).
2. Confirm **HUD compositing activation & pixel identity** via `LocalState\tiramisu.log` (`tfx: HUD composite active (...)`) and pixel-diff comparison of cropped HUD boxes between consecutive real/generated screenshots (`|gen - real| == 0` on static HUD elements during scrolling).
3. Confirm **camera-pan compensation** on Cuphead **Run & Gun** scrolling stages (`tfx: FG camera motion active (...)` in log), comparing **before** (`tfx_disable_camera=1`, Dispatch A flow-only baseline) vs **after** (`tfx_disable_camera=0`, Phase 2 camera enabled) screenshots and TV motion observation.
4. Confirm **default-off regression check**: with `tfx_upscale=0` restored, the app log shows zero `tfx: ... active` lines and no Phase 0/1/2 regression.

> **Reminder:** Phase 2 must prove real visual improvement honestly on console. If a feature falls back (e.g. Cuphead binds no DSV), record the logged fallback reason honestly — never fake a log line or screenshot.

---

## Prerequisites

- Tiramisu release built from the Phase 2 tree (`SKIP_GATE=1 TRT_JOBS=2 bash tools/release.sh`), installed on the Xbox via the Device Portal (`tools/deploy.sh install out/release/Tiramisu.msix out/release/dev.cer`).
- **Cuphead** (`PE32+ x64`, Unity Mono, D3D11) staged on the console shelf.
- Console display mode set to `60 Hz` in Xbox Settings -> TV & display options.
- Set shell variables on the workstation (never hardcode credentials in repo files):

```bash
export XBOX_IP="<console-ip>"
export GAME="Cuphead"
export DP_HOST="$XBOX_IP"
export DP_USER="<dev-portal-user>"
export DP_PASS="<dev-portal-password>"
```

Verify the Device Portal answers before starting:

```bash
tools/deploy.sh info
```

Identify Cuphead's profile directory `<LocalState>\profiles\title-<hash>\` by listing `LocalState\profiles\` via the Device Portal file endpoint.

---

## Remote Evidence Sources (Portal Flow Only)

| Evidence | How (remote) | What it proves |
|---|---|---|
| App log | Device Portal file endpoint -> `LocalState\tiramisu.log` (fetch after each pass; `grep tfx:`) | Depth classification (`FG depth disocclusion active` or honest fallback), HUD composite (`HUD composite active`), camera pan (`FG camera motion active` or fallback reason), zero compile errors |
| Screenshots | `tools/deploy.sh screenshot <path>` (portal) | Before (`tfx_disable_camera=1`) vs after (`tfx_disable_camera=0`) Run & Gun scroll pan frames, plus cropped static HUD diff checks |
| Portal System Performance | Device Portal (`https://<console-ip>:11443`) -> **System Performance** | GPU engine utilization % / frame-time overhead within 3ms FG / 4ms total budget |
| Profile file | Device Portal file endpoint -> `<LocalState>\profiles\title-<hash>\tiramisu.profile.ini` | Applies `tfx_upscale`, `tfx_disable_camera`, `tfx_disable_depth`, `tfx_disable_hud` per title cleanly on next launch |

Confirm global `tfx_upscale` defaults to `false` (default-off invariant) before starting.

---

## Step-by-Step Verification Sequence

### 1. Phase 2 Dispatch A Baseline Pass on Cuphead (`tfx_disable_camera=1`) — "Before" Pan Reference

1. Write `<LocalState>\profiles\title-<hash>\tiramisu.profile.ini` via the Device Portal file endpoint:
   ```ini
   frame_rate_cap=30
   vsync=1
   tfx_upscale=1
   tfx_mode=fsr1
   tfx_internal_width=1280
   tfx_internal_height=720
   tfx_sharpness=80
   tfx_disable_camera=1
   ```
2. **Ben on the TV:** launch Cuphead and enter a **Run & Gun** level (e.g. *Forest Follies* or *Treetop Trouble*) where the camera scrolls horizontally continuously while Cuphead runs, with bottom-left HP/Super HUD cards visible. Let shaders warm up ~10 seconds.
3. While Ben runs steadily across a scrolling section (normal play speed pan), capture consecutive portal screenshots for the **before** reference:
   ```bash
   tools/deploy.sh screenshot /tmp/tfx-p2-before-pan-1.png
   tools/deploy.sh screenshot /tmp/tfx-p2-before-pan-2.png
   ```
4. Pull `LocalState\tiramisu.log` via the portal file endpoint and inspect:
   ```bash
   grep -E "tfx:|d3d:" tiramisu.log | tail -n 40
   ```
   Expected log observations:
   - `tfx: FSR 1 (EASU + RCAS + integer) shader pipeline ready`
   - `tfx: FSR 3.1 optical-flow + frame-interpolation compute pipeline ready`
   - `tfx: FSR 3.1 FG active (1280x720, 7 OF levels, fg_mem=... MB)`
   - `tfx: camera motion disabled by config -> per-pixel flow mode`
   - Either `tfx: depth view identified (...)` + `tfx: FG depth disocclusion active (...)`, **or** `tfx: no depth view identified -> falling back to flow-only disocclusion` (record which Cuphead uses).
   - `tfx: HUD composite active (draws=... rects=... pre_cap=...)`
5. **Ben on the TV:** note any pan ghosting/border smear in the Run & Gun scroll before quitting Cuphead.

---

### 2. Full Phase 2 Pass on Cuphead (`tfx_disable_camera=0`, default) — "After" Pan + HUD + Depth Checks

1. Update `<LocalState>\profiles\title-<hash>\tiramisu.profile.ini` via the Device Portal file endpoint (removing `tfx_disable_camera=1` or setting `0` so all Phase 2 paths are active):
   ```ini
   frame_rate_cap=30
   vsync=1
   tfx_upscale=1
   tfx_mode=fsr1
   tfx_internal_width=1280
   tfx_internal_height=720
   tfx_sharpness=80
   tfx_disable_depth=0
   tfx_disable_hud=0
   tfx_disable_camera=0
   ```
2. **Ben on the TV:** launch Cuphead and reach the exact same **Run & Gun** scrolling section used in Step 1.
3. While Ben pans horizontally at the same normal run speed across the Run & Gun stage, capture **after** pan screenshots and an idle/HUD check screenshot:
   ```bash
   tools/deploy.sh screenshot /tmp/tfx-p2-after-pan-1.png
   tools/deploy.sh screenshot /tmp/tfx-p2-after-pan-2.png
   tools/deploy.sh screenshot /tmp/tfx-p2-hud-static-1.png
   # 1-2s later with HUD cards unchanged while world scrolls behind them:
   tools/deploy.sh screenshot /tmp/tfx-p2-hud-static-2.png
   ```
4. Pull `LocalState\tiramisu.log` via the portal file endpoint and verify all expected Phase 2 log lines:
   ```bash
   grep -E "tfx:|d3d:" tiramisu.log | tail -n 50
   ```
   Expected log checks:
   - **Depth-active log check:** `tfx: depth view identified (binding=OMSetRenderTargets:DSV ...)` and `tfx: FG depth disocclusion active (...)` (if Cuphead binds a scene DSV), or honest `tfx: no depth view identified -> falling back to flow-only disocclusion` if Cuphead renders depthless 2D. *(If Cuphead is depthless, also run one quick pass on a 3D DSV-bound title in the library using the same profile lines and confirm `tfx: FG depth disocclusion active` appears in `LocalState\tiramisu.log`.)*
   - **HUD log check:** `tfx: HUD composite active (draws=... rects=... pre_cap=...)`.
   - **Camera-pan log check:** `tfx: FG camera motion active (mv=(...,...)px inliers=...% ...)`, with fallback lines (`tfx: no reliable camera motion ... -> per-pixel flow`) appearing only during scene cuts or stationary menus.
5. **Offline workstation diff checks on the captured portal screenshots:**
   - **Pan before/after inspection (`TFX-ART-01` / `TFX-ART-02` / `TFX-ART-04`):** side-by-side compare `/tmp/tfx-p2-before-pan-*.png` vs `/tmp/tfx-p2-after-pan-*.png` along background edges, repeating terrain/fence details, and screen borders; grade against `docs/tfx-artifact-catalog.md`.
   - **HUD pixel-identity check (`TFX-ART-03`):** crop the static bottom-left HP/Super card bounding box (where HUD values did not change between captures) from `/tmp/tfx-p2-hud-static-1.png` and `/tmp/tfx-p2-hud-static-2.png` (and against a `tfx_upscale=0` baseline HUD crop) and run pixel-wise `|crop_a - crop_b|` diff to verify zero warp/smear/bleed on HUD glyphs and borders.
6. Record Device Portal **System Performance** GPU utilization / frame-time delta while scrolling at 30 -> 60 FPS.
7. **Ben on the TV:** verify smooth 60fps scrolling motion without visible pan ghosting or HUD warp, then quit Cuphead.

---

### 3. Default-Off Regression Check

1. Restore `<LocalState>\profiles\title-<hash>\tiramisu.profile.ini` via the Device Portal file endpoint to default-off:
   ```ini
   tfx_upscale=0
   frame_rate_cap=60
   vsync=1
   ```
2. **Ben on the TV:** launch Cuphead once more and enter gameplay briefly, then quit.
3. Pull `LocalState\tiramisu.log` via the portal file endpoint and verify:
   ```bash
   grep -E "tfx:" tiramisu.log | tail -n 30
   ```
   Expected observations:
   - Zero `tfx: ... active` lines (`FG active`, `FG depth disocclusion active`, `HUD composite active`, `FG camera motion active` must ALL be absent).
   - Game launches, renders, and responds to input identically to pre-TFX baseline with zero regressions.

---

## Results Template (Fill Only After Console Execution)

| Metric / Check | Value | Notes |
|---|---|---|
| Console / OS build | `CONSOLE-PENDING` | Series S/X & OS build from `tools/deploy.sh info` |
| Tiramisu package version | `CONSOLE-PENDING` | From `AppxManifest.xml` / portal package list |
| Prototype game & stage | `CONSOLE-PENDING` | Cuphead Run & Gun stage used (+ optional 3D title for DSV check) |
| `tfx: FG depth disocclusion active` log check | `CONSOLE-PENDING` | Exact line from `LocalState\tiramisu.log` (or honest depthless fallback) |
| `tfx: HUD composite active` log check | `CONSOLE-PENDING` | `draws=... rects=... pre_cap=...` from `LocalState\tiramisu.log` |
| `tfx: FG camera motion active` log check | `CONSOLE-PENDING` | `mv=... inliers=...` from `LocalState\tiramisu.log` |
| Cuphead Run & Gun pan before (`tfx_disable_camera=1`) vs after (`0`) | `CONSOLE-PENDING` | Portal screenshot comparison + TV observation |
| HUD pixel-identity screenshot diff (`|crop_gen - crop_real|`) | `CONSOLE-PENDING` | Cropped bottom-left HP/Super card diff (`diff_px` / max error) |
| GPU cost / pacing observation | `CONSOLE-PENDING` | Portal System Performance + Ben TV observation (target <= 3ms FG, <= 4ms total) |
| Default-off (`tfx_upscale=0`) regression check | `CONSOLE-PENDING` | Zero `tfx: ... active` log lines, zero behavior regression |
| Updated catalog grades (`TFX-ART-01`..`04`) | `CONSOLE-PENDING` | `cosmetic` / `noticeable` / `blocking` recorded in `docs/tfx-artifact-catalog.md` |
