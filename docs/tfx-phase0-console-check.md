# TFX Phase 0 — Console Verification Procedure

Status: **Pending console execution** (run once `:9127` is reachable on the target Xbox).
This document is an execution procedure and acceptance checklist only; no console numbers are claimed here.

## Goal

Close the console half of the TFX Phase 0 gate on a real Xbox Dev Mode unit:

1. A D3D11 guest renders internally at `1280x720` (720p) and upscales via AMD FSR 1 (`EASU + RCAS`) to a `2560x1440` (1440p) CoreWindow backbuffer.
2. Measure steady-state FPS before (native 1440p, TFX off) and after (720p -> 1440p, TFX on).
3. Measure the GPU cost of the `EASU + RCAS` pass in milliseconds.
4. Capture TV screenshots and verify visual parity / absence of color, gamma, overlay, or scaling regressions against native rendering, plus a default-off regression check.

---

## Prerequisites

- Tiramisu built from the Phase 0 tree (`SKIP_GATE=1 TRT_JOBS=2 bash tools/release.sh`), installed on the console, and launched on the TV so the LAN dashboard (`http://<console-ip>:9127`) is responding.
- Console display mode set to `2560x1440` (1440p) in Xbox Settings -> TV & display options. Confirm the CoreWindow swapchain size at startup in `/api/logs` (`d3d: CoreWindow buffers 2560x1440 ...`).
- A GPU-bound D3D11 test game already staged on the console shelf (referred to below as `<GAME>`). Avoid titles locked to a low framerate cap or unable to reach steady-state gameplay/benchmark scenes quickly.
- Set shell variables on the workstation (never hardcode credentials in repo files):

```bash
export XBOX_IP="<console-ip>"
export GAME="<URL-encoded-game-name>"
export DP_HOST="$XBOX_IP"
export DP_USER="<dev-portal-user>"
export DP_PASS="<dev-portal-password>"
```

Verify both endpoints before starting:

```bash
curl -fsS "http://$XBOX_IP:9127/api/status" | python3 -m json.tool
tools/deploy.sh info
```

---

## Exact Settings & API Calls to Enable / Configure TFX

TFX exposes five settings keys across the LAN HTTP API (`:9127`), `settings.ini`, per-game profiles (`tiramisu.profile.ini` / `title.json`), environment variables (`TIRAMISU_TFX_*`), and the TV Settings UI (Display section, rows 29-32):

| Key | Type / Range | Default | Purpose |
|---|---|---|---|
| `tfx_upscale` | bool (`0`/`1` or `true`/`false`) | `false` (`0`) | Master enable switch (off = legacy path) |
| `tfx_mode` | `auto` \| `fsr1` \| `integer` \| `rcas` | `auto` | Upscaling / sharpening mode |
| `tfx_internal_width` | `0` or `320..3840` | `1280` | Internal render width cap (`0` = native) |
| `tfx_internal_height` | `0` or `180..2160` | `720` | Internal render height cap (`0` = native) |
| `tfx_sharpness` | `0..100` | `80` | RCAS sharpening (`80` -> `0.20` stops, `100` -> `0.0`, `0` -> `1.0`) |

### Method A — Per-game profile via `:9127` (recommended)

Writes `<LocalState>\profiles\title-<hash>\tiramisu.profile.ini` without altering global defaults for other titles. Applied at the next launch by `settings_load_profile()`:

```bash
# Enable TFX (720p -> 1440p FSR 1) for <GAME>
curl -fsS -X PUT "http://$XBOX_IP:9127/api/game-profile/$GAME" \
  --data-binary $'tfx_upscale=1\ntfx_mode=fsr1\ntfx_internal_width=1280\ntfx_internal_height=720\ntfx_sharpness=80\nframe_rate_cap=0\nvsync=0\n'

# Read back to verify persistence
curl -fsS "http://$XBOX_IP:9127/api/game-profile/$GAME"
```

### Method B — Global settings via `:9127`

Updates `<LocalState>\settings.ini` and live host settings immediately:

```bash
# Inspect current global settings
curl -fsS "http://$XBOX_IP:9127/api/settings" | python3 -m json.tool

# Enable TFX globally
curl -fsS -X POST "http://$XBOX_IP:9127/api/settings" \
  -H "Content-Type: application/json" \
  -d '{"tfx_upscale":true,"tfx_mode":"fsr1","tfx_internal_width":1280,"tfx_internal_height":720,"tfx_sharpness":80,"frame_rate_cap":0,"vsync":0}'

# Restore default-off state after testing
curl -fsS -X POST "http://$XBOX_IP:9127/api/settings" \
  -H "Content-Type: application/json" \
  -d '{"tfx_upscale":false,"vsync":true,"frame_rate_cap":60}'
```

*(Note: during benchmark runs, `frame_rate_cap=0` and `vsync=0` remove the 60 Hz ceiling so FPS and GPU frame-time deltas reflect actual rendering headroom. Re-run with `vsync=1` if checking frame-pacing smoothness.)*

---

## Step-by-Step Verification Sequence

### 1. Baseline Pass (TFX Off, Native 1440p)

1. Ensure TFX is **disabled** for `<GAME>`:
   ```bash
   curl -fsS -X PUT "http://$XBOX_IP:9127/api/game-profile/$GAME" \
     --data-binary $'tfx_upscale=0\nframe_rate_cap=0\nvsync=0\n'
   ```
   (Confirm global `tfx_upscale` is also `false` via `GET /api/settings`.)
2. Launch `<GAME>`:
   ```bash
   curl -fsS -X POST "http://$XBOX_IP:9127/api/launch/$GAME"
   ```
   Poll `GET /api/status` until `"guest_running": true`. Advance the game to a repeatable, static-camera, GPU-heavy scene and let shaders warm up for ~10 seconds.
3. Confirm native resolution and absence of TFX activation:
   ```bash
   curl -fsS "http://$XBOX_IP:9127/api/render-status" | python3 -m json.tool
   curl -fsS "http://$XBOX_IP:9127/api/logs" | grep -E "CoreWindow|tfx:|d3d:" | tail -n 30
   ```
   Expected observations:
   - `d3d11_width` = `2560`, `d3d11_height` = `1440` (or the game's native 1440p request).
   - No `tfx: ... active` log lines.
4. Measure baseline FPS over a 10-second steady-state window using `d3d11_successful_presents` from `/api/render-status`:
   ```bash
   python3 - "$XBOX_IP" <<'PY'
   import json, sys, time, urllib.request
   url = f"http://{sys.argv[1]}:9127/api/render-status"
   def sample():
       with urllib.request.urlopen(url, timeout=5) as r:
           return time.monotonic(), json.load(r)
   t0, s0 = sample()
   time.sleep(10.0)
   t1, s1 = sample()
   dt = t1 - t0
   dp = s1["d3d11_successful_presents"] - s0["d3d11_successful_presents"]
   fps = dp / dt
   print(f"native_1440p: {dp} presents / {dt:.3f}s = {fps:.2f} FPS ({1000.0/fps:.2f} ms/frame), "
         f"res={s1['d3d11_width']}x{s1['d3d11_height']}")
   PY
   ```
5. Capture the native screenshot:
   ```bash
   tools/deploy.sh screenshot /tmp/tfx-native-1440p.png
   ```
6. Stop the guest:
   ```bash
   curl -fsS -X POST "http://$XBOX_IP:9127/api/stop"
   ```

### 2. Optional 720p Blit Reference Pass (for Differential GPU Pass Cost)

Phase 0 does not yet bracket `ps_easu`/`ps_rcas` with `D3D11_QUERY_TIMESTAMP` queries in `src/host/swapchain.cpp` or expose `trt_gpu_get_tfx_stats()` timing in `/api/render-status`. To isolate the `EASU + RCAS` GPU pass cost from the guest's own 720p rendering cost without modifying the binary:

1. Set the game's internal resolution (via in-game settings or profile/args) to `1280x720` with `tfx_upscale=0` so it renders at `1280x720` and uses the legacy `blit_texture_to_backbuffer` bilinear copy to `2560x1440`.
2. Reach the exact same camera/scene, run the same 10-second `/api/render-status` sampler above to record `fps_720p_blit` and `ms_720p_blit = 1000.0 / fps_720p_blit`.
3. Stop the guest (`POST /api/stop`).

### 3. TFX Upscale Pass (720p -> 1440p via FSR 1 EASU + RCAS)

1. Restore the game's requested resolution to `2560x1440` (if changed in step 2) and enable TFX `fsr1` at `1280x720`:
   ```bash
   curl -fsS -X PUT "http://$XBOX_IP:9127/api/game-profile/$GAME" \
     --data-binary $'tfx_upscale=1\ntfx_mode=fsr1\ntfx_internal_width=1280\ntfx_internal_height=720\ntfx_sharpness=80\nframe_rate_cap=0\nvsync=0\n'
   ```
2. Launch `<GAME>` (`POST /api/launch/$GAME`) and navigate to the exact same scene.
3. Verify TFX activation in logs and render telemetry:
   ```bash
   curl -fsS "http://$XBOX_IP:9127/api/logs" | grep -E "tfx:|CoreWindow|d3d:" | tail -n 30
   curl -fsS "http://$XBOX_IP:9127/api/render-status" | python3 -m json.tool
   ```
   Expected log and telemetry lines:
   - `tfx: FSR 1 (EASU + RCAS + integer) shader pipeline ready` (and zero `tfx: FSR1 compile ... failed` errors)
   - `tfx: easu+rcas active (1280x720 -> 2560x1440, est=17.6 MB)`
   - `/api/render-status`: `d3d11_width` = `1280`, `d3d11_height` = `720`, `d3d11_stable_backbuffer` = `1`.
4. Measure TFX FPS over the same 10-second steady-state window:
   ```bash
   python3 - "$XBOX_IP" <<'PY'
   import json, sys, time, urllib.request
   url = f"http://{sys.argv[1]}:9127/api/render-status"
   def sample():
       with urllib.request.urlopen(url, timeout=5) as r:
           return time.monotonic(), json.load(r)
   t0, s0 = sample()
   time.sleep(10.0)
   t1, s1 = sample()
   dt = t1 - t0
   dp = s1["d3d11_successful_presents"] - s0["d3d11_successful_presents"]
   fps = dp / dt
   print(f"tfx_720p_to_1440p: {dp} presents / {dt:.3f}s = {fps:.2f} FPS ({1000.0/fps:.2f} ms/frame), "
         f"res={s1['d3d11_width']}x{s1['d3d11_height']}")
   PY
   ```
5. Capture the TFX TV screenshot:
   ```bash
   tools/deploy.sh screenshot /tmp/tfx-720p-to-1440p.png
   ```
6. Also verify overlay compositing while TFX is active: toggle the in-game overlay (`POST http://$XBOX_IP:9127/api/overlay`), capture a screenshot, confirm crisp overlay rendering over the upscaled frame, then toggle it closed (`POST /api/overlay`).
7. Stop the guest:
   ```bash
   curl -fsS -X POST "http://$XBOX_IP:9127/api/stop"
   ```

### 4. Measuring GPU Cost of EASU + RCAS (ms)

Use either or both of the following methods (note the GPU-bound requirement on method 1):

1. **Differential frame-time delta (GPU-bound, `vsync=0`, `frame_rate_cap=0`)**:
   - Compute `tfx_frame_ms = 1000.0 / fps_tfx` and `blit720_frame_ms = 1000.0 / fps_720p_blit`.
   - `easu_rcas_cost_ms = tfx_frame_ms - blit720_frame_ms` (cost above a single bilinear blit) and `net_frame_savings_ms = (1000.0 / fps_native_1440p) - tfx_frame_ms`.
   - If the game is CPU-bound in the test scene, `easu_rcas_cost_ms` will measure ~0 ms because the GPU cost hides in CPU slack; note that explicitly if observed.
2. **Direct GPU pass timing (exact EASU + RCAS duration)**:
   - Open Xbox Device Portal (`https://<console-ip>:11443`) -> **System Performance** while the TFX run is active to verify GPU engine utilization delta vs the 720p blit pass, **or**
   - For isolated per-shader millisecond measurements on CPU-bound titles, add `D3D11_QUERY_TIMESTAMP_DISJOINT` + `D3D11_QUERY_TIMESTAMP` queries around `ps_easu` and `ps_rcas` in `upscale_d3d11_present()` (`src/host/swapchain.cpp`) as a follow-up and log / expose `easu_rcas_ms` in `/api/render-status`.

### 5. Screenshot Comparison & No-Visual-Regression Verdict

Inspect `/tmp/tfx-native-1440p.png` and `/tmp/tfx-720p-to-1440p.png` side by side (and compute objective metrics if helpful, e.g., `ffmpeg` SSIM/PSNR or cropped pixel comparison):

Check all of the following before issuing a pass verdict:
- **Dimensions**: both screenshots are `2560x1440` (or full CoreWindow dimensions).
- **Color & gamma**: no washed-out sRGB, no crushed blacks, no R/B channel swap (verify `src_color_mode` for UNORM / sRGB / FP16 targets).
- **Edges & text**: 3D geometry and thin edges show FSR 1 EASU edge reconstruction + RCAS crispness without severe ringing/haloing at `tfx_sharpness=80` (`0.2` stops).
- **Stability**: zero black frames, zero flickering/garbage pixels, zero `DXGI_ERROR_DEVICE_REMOVED` or `tfx: FSR1 compile ... failed` log lines.
- **Default-off no-op check**: restore `tfx_upscale=0` (`PUT /api/game-profile/$GAME`), launch once more, confirm `/api/render-status` returns to native `d3d11_width`/`d3d11_height`, `/api/logs` shows no `tfx: ... active` line, and TV output matches the baseline screenshot.

---

## Results Template (Fill Only After Console Execution)

| Metric | Value | Notes |
|---|---|---|
| Console / OS build | `PENDING` | e.g. Series S / X, OS version from `/api/os/info` |
| Tiramisu package version | `PENDING` | from `AppxManifest.xml` / `/api/app/packagemanager/packages` |
| Test game (`<GAME>`) | `PENDING` | D3D11 title + scene used |
| CoreWindow display resolution | `PENDING` | expected `2560x1440` |
| Guest render resolution (TFX off) | `PENDING` | `d3d11_width x d3d11_height` |
| Guest render resolution (TFX on) | `PENDING` | expected `1280x720` |
| FPS before (native 1440p, TFX off) | `PENDING` | `vsync=0, frame_rate_cap=0` |
| FPS reference (720p blit, TFX off) | `PENDING` | `vsync=0, frame_rate_cap=0` |
| FPS after (720p -> 1440p, TFX `fsr1`) | `PENDING` | `vsync=0, frame_rate_cap=0` |
| EASU + RCAS GPU cost (ms) | `PENDING` | differential `ms` or profiler `ms` |
| Estimated TFX VRAM (`est=`) | `PENDING` | expected `17.6 MB` for 1280x720 -> 2560x1440 4 Bpp |
| Screenshot comparison verdict | `PENDING` | native vs FSR 1 visual parity + default-off check |
| Overall Phase 0 console gate verdict | `PENDING` | PASS / FAIL + any follow-up items |
