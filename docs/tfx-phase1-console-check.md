# TFX Phase 1 — Console Verification Procedure

Status: **Pending console execution** (run after the Phase 1 build is deployed via the Device Portal).

This document is an execution procedure and acceptance checklist only; no console numbers are claimed here.

## How console verification works now (Ben, 2026-12-07)

- **:9127 is NOT a blocker and is never fixed or chased.** Do not ask Ben to fix it. The app's own `:9127` API (game-profile PUT, launch POST, render-status, logs, stop) is down and is NOT part of this procedure.
- **Deploy through the Device Portal** install path (`tools/deploy.sh install <msix> <cer>` — the install terminates the app as part of deployment; that is the sanctioned upgrade path, not a force-kill).
- **Verify remotely via the portal file endpoint** (`LocalState\tiramisu.log`) and **portal screenshots** (`tools/deploy.sh screenshot`).
- **Launching a game and remote input need Ben tapping on the TV** — that part is his, not a blocker for building or deploying. Profile configuration is done by writing the profile file (see below), not by API.
- What `:9127` would add if it ever returns (FPS counters, `tfx_fg_generated_frames` / `tfx_fg_real_frames`, `d3d11_successful_presents` rates): the measurement scripts for those are kept at the end of this document for that day. Until then, FPS / jitter / latency are observed by Ben on the TV and recorded in the results table as observed values, and the FG counters are `NOT-AVAILABLE-REMOTELY` — never invented.

## Goal

Close the console half of the TFX Phase 1 flow-only frame-generation gate on a real Xbox Dev Mode unit using the provisional prototype title (**Cuphead**):

1. Verify **30 FPS guest -> 60 FPS displayed** alternation (`real, generated, real, generated...`) on Cuphead (`frame_rate_cap=30` + `tfx_upscale=1`, `1280x720` internal -> display output via FSR 1).
2. Measure steady-state FPS **before** (`frame_rate_cap=30`, `tfx_upscale=0`) and **after** (`frame_rate_cap=30`, `tfx_upscale=1`).
3. Measure frame **pacing jitter**, **added input-to-photon latency** (expected ~+1 guest frame = ~33.3 ms minimum pipeline buffering overhead for `prev + curr` interpolation, plus GPU pass time), **GPU cost (ms)**, and **memory overhead**.
4. Capture TV screenshots across fast-motion, disocclusion, HUD-overlap, and fine-edge scenes and grade all four artifact classes in `docs/tfx-artifact-catalog.md` (`cosmetic` / `noticeable` / `blocking`), plus confirm default-off parity when `tfx_upscale=0`.

> **Reminder:** Phase 1 is a **measurement baseline**, not a shippable end-user release. Report measured artifacts honestly per `docs/tfx-artifact-catalog.md`.

---

## Prerequisites

- Tiramisu built from the Phase 1 tree (`SKIP_GATE=1 TRT_JOBS=2 bash tools/release.sh`), installed on the console via the Device Portal, and launched on the TV.
- **Cuphead** (`PE32+ x64`, Unity Mono, D3D11) staged on the console shelf.
- Console display mode confirmed in Xbox Settings -> TV & display options (`60 Hz` output mode for the `30 -> 60` check).
- Set shell variables on the workstation (never hardcode credentials in repo files):

```bash
export XBOX_IP="<console-ip>"
export GAME="Cuphead"
export DP_HOST="$XBOX_IP"
export DP_USER="<dev-portal-user>"
export DP_PASS="<dev-portal-password>"
```

Verify the portal before starting:

```bash
tools/deploy.sh info
```

The portal must answer and list Tiramisu installed. There is no `:9127` check in this procedure.

---

## Remote evidence sources (the only ones used)

| Evidence | How (remote) | What it proves |
|---|---|---|
| App log | Device Portal file endpoint -> `LocalState\tiramisu.log` (fetch after each pass; `grep tfx:`) | FG pipeline ready, `tfx: FSR 3.1 FG active (1280x720, 7 OF levels, fg_mem=... MB)`, zero `tfx:` compile-failure lines |
| Screenshots | `tools/deploy.sh screenshot <path>` (portal) | Dashboard / game visible, artifact captures per `docs/tfx-artifact-catalog.md` |
| Portal System Performance | Device Portal (`https://<console-ip>:11443`) -> **System Performance** | GPU engine utilization % / frame-time delta, private working set vs. baseline |
| Profile file | Device Portal file endpoint -> `<LocalState>\profiles\title-<hash>\tiramisu.profile.ini` (find Cuphead's `title-<hash>` dir by listing `LocalState\profiles\`; write the lines below; the app applies it at next launch via `settings_load_profile()`) | Per-game config without the API |

Confirm global `tfx_upscale` starts `false` (default-off invariant): the shipped default is off; the profile file is the only thing that turns it on per title, and step 4 verifies the log has zero `tfx: ... active` lines with it off.

---

## Step-by-Step Verification Sequence

### 1. Baseline Pass (30 FPS Capped, TFX Off)

1. Write Cuphead's per-game profile (`<LocalState>\profiles\title-<hash>\tiramisu.profile.ini`, via the Device Portal file endpoint — list `LocalState\profiles\` to find Cuphead's `title-<hash>` dir):
   ```
   frame_rate_cap=30
   vsync=1
   tfx_upscale=0
   ```
2. **Ben on the TV:** launch Cuphead and navigate to an active gameplay stage (e.g., an Inkwell Isle 1 boss fight or Run & Gun level with scrolling background, projectiles, and corner HUD visible). Let shaders warm up ~10 seconds.
3. Verify TFX is inactive (remote, from the portal file endpoint):
   ```bash
   # fetch LocalState\tiramisu.log via the portal file endpoint (dp.py log), then:
   grep -E "tfx:|CoreWindow|d3d:" tiramisu.log | tail -n 30
   ```
   Expected observations:
   - Zero `tfx: ... active` log lines (the `tfx: FSR 1 ... ready` line may appear at startup; `FG active` must not).
4. Measure baseline FPS: **observed by Ben on the TV** (game feels / displays at the capped 30) + portal screenshot. Precise present-rate numbers need `:9127` (see appendix) and are recorded as `OBSERVED` until then.
5. Record baseline GPU / memory from Xbox Device Portal (`https://<console-ip>:11443` -> **System Performance**) and capture the baseline screenshot:
   ```bash
   tools/deploy.sh screenshot /tmp/tfx-p1-baseline-30fps.png
   ```
6. **Ben on the TV:** quit Cuphead (the next deploy's install terminates the app if a reinstall is needed; do not force-kill anything).

---

### 2. Optional Spatial-Only Pass (`tfx_upscale=1`, `disable_frame_gen`) — Differential GPU Cost Reference

*(Optional if `disable_frame_gen` build/env override is enabled for isolated FG GPU-ms delta; otherwise compare Phase 1 `tfx_upscale=1` against the baseline above and Device Portal GPU engine utilization.)*

If isolating FSR 3.1 FG GPU pass time (`ms`) from Phase 0 FSR 1 (`EASU+RCAS`) + Cuphead rendering:
- Run with `TIRAMISU_TFX_DISABLE_FG` / spatial-only build or compare Device Portal GPU engine time (`frame_time_30_fg - frame_time_30_spatial` vs GPU headroom). Note explicitly in the results table if GPU cost is absorbed inside the 33.3 ms guest interval (CPU/cap-bound) vs. directly measured via D3D11 timestamp queries.

---

### 3. Phase 1 Frame Generation Pass (`frame_rate_cap=30` + `tfx_upscale=1`, 30 -> 60)

1. Enable TFX for Cuphead via its per-game profile (`<LocalState>\profiles\title-<hash>\tiramisu.profile.ini`, via the Device Portal file endpoint):
   ```
   frame_rate_cap=30
   vsync=1
   tfx_upscale=1
   tfx_mode=fsr1
   tfx_internal_width=1280
   tfx_internal_height=720
   tfx_sharpness=80
   ```
2. **Ben on the TV:** launch Cuphead and reach the exact same gameplay stage.
3. Verify FSR 1 + FSR 3.1 Optical-Flow Frame Generation activation (remote, from the portal file endpoint):
   ```bash
   # fetch LocalState\tiramisu.log via the portal file endpoint (dp.py log), then:
   grep -E "tfx:|CoreWindow|d3d:" tiramisu.log | tail -n 30
   ```
   Expected log lines:
   - `tfx: FSR 1 (EASU + RCAS + integer) shader pipeline ready`
   - `tfx: FSR 3.1 optical-flow + frame-interpolation compute pipeline ready` (zero compile-failed lines)
   - `tfx: FSR 3.1 FG active (1280x720, 7 OF levels, fg_mem=... MB)`
   - The per-frame counters (`tfx_fg_generated_frames`, `tfx_fg_real_frames`, `d3d11_successful_presents`) live only in `:9127` `/api/render-status` and are `NOT-AVAILABLE-REMOTELY` — the 30 -> 60 alternation is confirmed by Ben watching the TV (motion visibly smoother at 60) plus the `FG active` log line, not by a counter.
4. Measure displayed FPS, pacing, and latency:
   - **Displayed FPS / pacing:** observed by Ben on the TV (smooth 60 vs. capped 30; note any visible stutter). Precise present-rate + jitter numbers need `:9127` (see appendix).
   - **Added latency:** record high-speed phone camera (120/240fps) button-press-to-muzzle-flash / jump-frame response comparing `tfx_upscale=0 (cap=30)` vs `tfx_upscale=1 (cap=30)`, and compute `added_latency_ms = latency_fg - latency_baseline`. Algorithmic floor: holding `prev_real` until `curr_real` arrives adds 1 guest frame interval (`33.33 ms` at 30 FPS) before `G` + `R` present, minus any presentation overlap.
   - **GPU ms & memory:** Device Portal (`https://<console-ip>:11443`) -> **System Performance** while running Cuphead in steady-state gameplay; record GPU engine utilization % / frame-time delta and private working set vs. baseline. Memory budget cross-check: `trt_tfx_estimate_memory(..., frame_gen_enabled=true)` (offline value from the gate).
5. Capture **artifact screenshots** per `docs/tfx-artifact-catalog.md`:
   - `TFX-ART-01` (fast motion — parry/projectile/dash burst): `tools/deploy.sh screenshot /tmp/tfx-p1-art-ghosting.png`
   - `TFX-ART-02` (disocclusion — large moving boss/foreground silhouette over textured backdrop): `tools/deploy.sh screenshot /tmp/tfx-p1-art-disocclusion.png`
   - `TFX-ART-03` (HUD/text — bottom-left HP/Super cards + floating text over scrolling/shaking background): `tools/deploy.sh screenshot /tmp/tfx-p1-art-hud.png`
   - `TFX-ART-04` (edge shimmer — fine hand-drawn outlines / film-grain idle or slow scroll): `tools/deploy.sh screenshot /tmp/tfx-p1-art-shimmer.png`
   - Also open the in-game overlay from the TV briefly to verify overlay compositing works over alternating `generated` / `real` frames without flicker, then close it.
6. **Ben on the TV:** quit Cuphead.

---

### 4. Default-Off Regression Check

1. Restore Cuphead's profile (`<LocalState>\profiles\title-<hash>\tiramisu.profile.ini`, via the Device Portal file endpoint) to:
   ```
   tfx_upscale=0
   frame_rate_cap=60
   vsync=1
   ```
2. **Ben on the TV:** launch Cuphead once more; confirm from the portal-fetched log that there are zero `tfx: ... active` lines, then quit.

---

## Results Template (Fill Only After Console Execution)

| Metric | Value | Notes |
|---|---|---|
| Console / OS build | `CONSOLE-PENDING` | e.g. Series S, OS version from the portal |
| Tiramisu package version | `CONSOLE-PENDING` | from `AppxManifest.xml` / portal package list |
| Prototype game & scene | `CONSOLE-PENDING` | Cuphead (provisional), stage/boss used |
| Guest render / display res | `CONSOLE-PENDING` | e.g. `1280x720 -> 1920x1080` or `2560x1440` |
| FPS before (`frame_rate_cap=30, tfx_upscale=0`) | `CONSOLE-PENDING` | expected ~30 (observed on TV until :9127 returns) |
| FPS after (`frame_rate_cap=30, tfx_upscale=1`) | `CONSOLE-PENDING` | expected ~60 displayed (observed on TV until :9127 returns) |
| FG counters (`fg_generated_frames` / `fg_real_frames` / `d3d11_successful_presents`) | `NOT-AVAILABLE-REMOTELY` | live only in `:9127` `/api/render-status`; see appendix |
| Pacing jitter | `CONSOLE-PENDING` | observed on TV until :9127 returns |
| Added latency (ms) | `CONSOLE-PENDING` | high-speed input-to-photon delta (`latency_fg - latency_baseline`) |
| GPU cost / headroom (ms / % util) | `CONSOLE-PENDING` | Device Portal GPU engine delta vs. 30fps baseline |
| `tfx: FSR 3.1 FG active` log line | `CONSOLE-PENDING` | from portal-fetched `LocalState\tiramisu.log` |

---

## Appendix — measurement scripts for the day `:9127` returns

These scripts are NOT part of the remote procedure above. They are kept here so that, if the app's `:9127` API ever comes back, the precise present-rate / jitter / counter measurements can be run unchanged.

Baseline FPS over a 10-second steady-state window (polls `/api/render-status`):

```bash
python3 - "$XBOX_IP" <<'PY'
import json, statistics, sys, time, urllib.request
url = f"http://{sys.argv[1]}:9127/api/render-status"
def sample():
    with urllib.request.urlopen(url, timeout=5) as r:
        return time.monotonic(), json.load(r)
samples = []
t0, s0 = sample()
prev_t, prev_p = t0, s0["d3d11_successful_presents"]
for _ in range(20):
    time.sleep(0.5)
    t, s = sample()
    dp = s["d3d11_successful_presents"] - prev_p
    dt = t - prev_t
    if dt > 0:
        samples.append(dp / dt)
    prev_t, prev_p = t, s["d3d11_successful_presents"]
t1, s1 = prev_t, s
total_dt = t1 - t0
total_dp = s1["d3d11_successful_presents"] - s0["d3d11_successful_presents"]
fps = total_dp / total_dt
print(f"baseline_30_cap: {total_dp} presents / {total_dt:.3f}s = {fps:.2f} FPS "
      f"({1000.0/fps:.2f} ms/frame), 0.5s-bin stdev={statistics.pstdev(samples):.2f} FPS, "
      f"res={s1['d3d11_width']}x{s1['d3d11_height']}, commit_mib={s1['guest_commit_mib']}")
PY
```

Frame-generation pass (real/gen ratio + jitter, same polling):

```bash
python3 - "$XBOX_IP" <<'PY'
import json, statistics, sys, time, urllib.request
url = f"http://{sys.argv[1]}:9127/api/render-status"
def sample():
    with urllib.request.urlopen(url, timeout=5) as r:
        return time.monotonic(), json.load(r)
bins = []
t0, s0 = sample()
prev_t, prev_p = t0, s0["d3d11_successful_presents"]
for _ in range(20):
    time.sleep(0.5)
    t, s = sample()
    dp = s["d3d11_successful_presents"] - prev_p
    dt = t - prev_t
    if dt > 0:
        bins.append(dp / dt)
    prev_t, prev_p = t, s["d3d11_successful_presents"]
t1, s1 = prev_t, s
dt = t1 - t0
dp = s1["d3d11_successful_presents"] - s0["d3d11_successful_presents"]
dgen = s1["tfx_fg_generated_frames"] - s0["tfx_fg_generated_frames"]
dreal = s1["tfx_fg_real_frames"] - s0["tfx_fg_real_frames"]
fps = dp / dt
print(f"tfx_phase1_30_to_60: {dp} presents / {dt:.3f}s = {fps:.2f} FPS ({1000.0/fps:.2f} ms/frame), "
      f"real={dreal/dt:.2f}/s gen={dgen/dt:.2f}/s, 0.5s-bin stdev={statistics.pstdev(bins):.2f} FPS, "
      f"alloc_mb={s1['tfx_allocated_bytes']/(1024*1024):.2f}, commit_mib={s1['guest_commit_mib']}")
PY
```
