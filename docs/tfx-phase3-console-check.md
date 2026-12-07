# TFX 1.2 Phase 3 — Console Verification Procedure

Status: **Pending console execution** (run after the Phase 3 build is deployed via the Device Portal).

This document is an execution procedure and acceptance checklist only; no console numbers are claimed here.

## How console verification works now (Ben, 2026-12-07)

- **:9127 is NOT a blocker and is never fixed or chased.** Do not ask Ben to fix it. The app's own `:9127` API is not part of this procedure.
- **Deploy through the Device Portal** install path (`tools/deploy.sh install <msix> <cer>` — the install terminates the app cleanly as part of deployment; that is the sanctioned upgrade path, never a force-kill).
- **Verify remotely via the portal file endpoint** (`LocalState\tiramisu.log`) and **portal screenshots** (`tools/deploy.sh screenshot`).
- **Configure per-game settings via `<LocalState>\profiles\title-<hash>\tiramisu.profile.ini`** through the Device Portal file endpoint (or via the LAN dashboard UI / `:9120/api/settings?game=<title>` and Settings -> Display -> `TFX Frame Generation` on the TV).
- **Launching a game and remote input need Ben on the TV** — Ben launches the title, observes pacing/smoothness/fallback on TV, and toggles `TFX Frame Generation` in the console UI when testing dashboard controls.

## Goal

Close the console half of the TFX 1.2 Phase 3 gate (sub-2ms waitable swapchain pacing, adaptive headroom fallback + 3000ms anti-flap hysteresis, data-driven per-game profiles, and live `off` / `auto` / `on` dashboard toggle) on a real Xbox Dev Mode unit:

1. Confirm **default-off baseline** (`tfx_frame_gen=off`, `tfx_upscale=0`) across opted-out and profiled titles: zero `tfx:` waitable/FG activation log lines, `BufferCount=2` / `Flags=0`, and identical behavior to pre-TFX (`b33dab4` / Phase 2 baseline).
2. Confirm **per-game profile propagation & live toggle** (`Cuphead` `enabled=true / flow-only`, `Celeste` `enabled=false / flow-only`, `Risk of Rain 2` `enabled=true / depth`) via `<game>\.tiramisu\profile.json` and Display Settings row `TFX Frame Generation` (`off` / `auto` / `on`) + `:9120/api/settings?game=<title>`.
3. Confirm **waitable CoreWindow swapchain pacing** (`tfx: CoreWindow waitable swapchain active (latency=2, buffers=3)`) on **Cuphead** (`frame_rate_cap=30`, `tfx_frame_gen=auto` or `on`), with smooth 30 -> 60 TV cadence (`< 2 ms` pacing jitter target).
4. Confirm **adaptive headroom fallback & anti-flap hysteresis** on **Risk of Rain 2** under heavy GPU load (`tfx: adaptive FG disabled (..., headroom=..., fg=..., dt=...) -> ungenerated fallback` and `tfx: adaptive FG re-enabled (..., headroom=... after cooldown)`), verifying clean ungenerated fallback with zero stutter, partial frames, or oscillation.

> **Reminder:** Phase 3 offline tests only verify software policy, adaptive governor, pacer cadence, profiles, dashboard toggle, and UWP compilation. Never claim hardware metrics until executed on the Xbox with Ben on the TV.

---

## Prerequisites

- Release MSIX built from `/tmp/tiramisu-tfx2` (`SKIP_GATE=1 TRT_JOBS=2 bash tools/release.sh`), installed on the Xbox via the Device Portal (`tools/deploy.sh install out/release/Tiramisu.msix out/release/dev.cer`).
- **Cuphead** (`PE32+ x64`, Unity Mono, D3D11), **Celeste** (FNA, 60fps opted-out), and **Risk of Rain 2** (`PE32+ x64`, Unity Mono, D3D11) staged on the console shelf.
- Console display mode set to `60 Hz` in Xbox Settings -> TV & display options.
- Set shell variables on the workstation (never hardcode credentials in repo files):

```bash
export XBOX_IP="<console-ip>"
export DP_HOST="$XBOX_IP"
export DP_USER="<dev-portal-user>"
export DP_PASS="<dev-portal-password>"
```

Verify the Device Portal answers before starting:

```bash
tools/deploy.sh info
```

---

## Remote Evidence Sources

| Evidence | How (remote) | What it proves |
|---|---|---|
| App log | Device Portal file endpoint -> `LocalState\tiramisu.log` (fetch after each pass; `grep tfx:`) | Waitable swapchain (`CoreWindow waitable swapchain active (latency=2, buffers=3)`), FG active, adaptive disable/re-enable lines (`adaptive FG disabled` / `adaptive FG re-enabled`), zero compile errors |
| Screenshots | `tools/deploy.sh screenshot <path>` (portal) | Clean HUD, smooth motion, clean ungenerated fallback frames |
| Portal System Performance | Device Portal (`https://<console-ip>:11443`) -> **System Performance** | GPU engine utilization % / frame-time headroom before & during fallback |
| Profile / Settings | `<LocalState>\profiles\title-<hash>\tiramisu.profile.ini` via portal file endpoint (or `:9120/api/settings?game=<title>`) + `<game>\.tiramisu\profile.json` | Applies `tfx_frame_gen=off\|auto\|on` per title and records `tfx_fg` metadata cleanly |

---

## Step-by-Step Verification Sequence

### 1. Default-Off Baseline Verification

1. Before enabling TFX Frame Generation on any title, inspect global settings (Display Settings -> `TFX Frame Generation` on TV, or `GET http://<console>:9120/api/settings`) and confirm `tfx_frame_gen` is `"off"` and `tfx_upscale` is `false`.
2. Launch **Celeste** (or **Cuphead** while global `tfx_frame_gen=off` and `tiramisu.profile.ini` omits TFX overrides).
3. Pull `LocalState\tiramisu.log` via the portal file endpoint and verify:
   ```bash
   grep -E "tfx:|CoreWindow" tiramisu.log | tail -n 30
   ```
   Expected observations:
   - Zero `tfx: CoreWindow waitable swapchain active`, zero `tfx: FSR 3.1 FG active`, and zero `tfx: adaptive FG` lines.
   - Frame timing, visual output, and TV feel match pre-TFX (`b33dab4` / Phase 2 baseline).

---

### 2. Per-Game Profiles & Live Dashboard Toggle

1. Inspect `<game>\.tiramisu\profile.json` written at mount for seeded titles:
   - **Cuphead**: `"tfx_fg": { "enabled": true, "depth": "flow-only", "reason": "..." }`
   - **Celeste**: `"tfx_fg": { "enabled": false, "depth": "flow-only", "reason": "..." }`
   - **Risk of Rain 2**: `"tfx_fg": { "enabled": true, "depth": "depth", "reason": "..." }`
2. Verify **Settings -> Display -> `TFX Frame Generation`** on TV cycles `off -> auto -> on` and persists across relaunch, and verify per-game dashboard override (`POST /api/settings?game=Celeste` with `{"tfx_frame_gen":"on"}` or `tiramisu.profile.ini` `tfx_frame_gen=on`/`off`) overrides `auto` without altering global defaults.

---

### 3. Waitable Swapchain Pacing Verification (`< 2 ms` Jitter Target)

1. Set **Cuphead** (`tiramisu.profile.ini` or per-game toggle) to:
   ```ini
   frame_rate_cap=30
   vsync=1
   tfx_frame_gen=auto
   ```
2. **Ben on the TV:** launch Cuphead and enter gameplay (e.g. a Run & Gun scrolling stage). Let shaders warm up ~10 seconds.
3. Pull `LocalState\tiramisu.log` via the portal file endpoint and inspect:
   ```bash
   grep -E "tfx:" tiramisu.log | tail -n 40
   ```
   Expected observations:
   - `tfx: CoreWindow waitable swapchain active (latency=2, buffers=3)`
   - `tfx: FSR 3.1 FG active (1280x720, 7 OF levels, fg_mem=... MB)`
4. Capture consecutive portal screenshots and confirm with **Ben on the TV** that 30 -> 60 cadence is even and free of pacing judder (`< 2 ms` target).

---

### 4. Adaptive Fallback & Anti-Flap Hysteresis Under Headroom Loss

1. Set **Risk of Rain 2** to `tfx_frame_gen=auto` and launch on TV.
2. Enter a heavy combat wave / elevated GPU load scene so headroom drops below `6.0 ms` (or FG GPU cost `> 5.0 ms` / guest overrun `> 38.5 ms`).
3. Pull `LocalState\tiramisu.log` via the portal file endpoint and check:
   - `tfx: adaptive FG disabled (headroom-low|fg-overbudget|frame-overrun, headroom=...ms, fg=...ms, dt=...ms) -> ungenerated fallback`
   - Clean ungenerated fallback frames on TV (no partial/half-interpolated frame, no swapchain stall, no rapid on/off flapping during borderline load).
   - Once load clears for `>= 3000 ms` + `15` consecutive frames with `>= 9.0 ms` headroom, `tfx: adaptive FG re-enabled (recovered, headroom=...ms after cooldown)` logs cleanly without immediate re-disable.

---

## Results Template (Fill Only After Console Execution)

| Metric / Check | Value | Notes |
|---|---|---|
| Console / OS build | `CONSOLE-PENDING` | Series S/X & OS build from `tools/deploy.sh info` |
| Tiramisu package version | `CONSOLE-PENDING` | From `AppxManifest.xml` / portal package list |
| Default-off (`tfx_frame_gen=off`) & Celeste opted-out check | `CONSOLE-PENDING` | Zero `tfx:` FG/waitable lines, identical to pre-TFX |
| Per-game `profile.json` (`Cuphead`, `Celeste`, `Risk of Rain 2`) | `CONSOLE-PENDING` | `tfx_fg` enabled/depth/reason verified at mount |
| Dashboard UI + `/api/settings` `off`/`auto`/`on` toggle | `CONSOLE-PENDING` | Persists across relaunch; per-game override isolated |
| Waitable swapchain log (`latency=2, buffers=3`) | `CONSOLE-PENDING` | Exact line from `LocalState\tiramisu.log` |
| Cuphead 30 -> 60 TV pacing observation | `CONSOLE-PENDING` | Portal screenshots + Ben TV smoothness observation |
| Risk of Rain 2 adaptive fallback log (`adaptive FG disabled`) | `CONSOLE-PENDING` | Exact log line + clean ungenerated frame verification |
| Anti-flap cooldown & recovery (`>= 3000 ms`, `>= 9.0 ms`) | `CONSOLE-PENDING` | `adaptive FG re-enabled` log + zero oscillation on TV |
