# TFX 1.2 — Frame Generation Artifact Catalog (Phases 1–4 Offline Baseline)

Status: **Console verification pending** (all console severity gradings and screenshot captures remain `CONSOLE-PENDING` until the TFX 1.2 build is deployed via the Device Portal and the checks in `docs/tfx-phase1-console-check.md`, `docs/tfx-phase2-console-check.md`, and `docs/tfx-phase3-console-check.md` are executed; `:9127` is NOT required and is never a blocker — Ben, 2026-12-07).

## Purpose & Baseline Scope

TFX 1.2 (Mascarpone) runs AMD FidelityFX FSR 3.1 optical-flow frame generation at internal render resolution (`prev_real` + `curr_real` color frames + Phase 2 optional depth disocclusion, HUD compositing, and global camera pan compensation + Phase 3/4 waitable swapchain pacing and adaptive headroom governor). Every generated midpoint frame (`t = 0.5`) is subsequently spatial-upscaled once by Phase 0 FSR 1 (`EASU + RCAS`).

Phase 1 established the **flow-only measurement baseline** (expected visual artifacts motivating Phase 2). Phase 2 added depth-assisted disocclusion, late-draw HUD compositing, and dominant global camera-pan compensation. Phase 3 added waitable CoreWindow swapchain pacing (`< 2 ms` target), adaptive headroom fallback + 3000 ms anti-flap hysteresis, data-driven per-game profiles, and live `off` / `auto` / `on` controls. Phase 4 tuned adaptive/pacer thresholds from offline evidence and recorded parked console-only items per title. All Phase 2–4 behavioral claims below are marked **OFFLINE expectation** until real Xbox Series S captures replace `CONSOLE-PENDING`.

## Severity Rubric (Applied When Measured on Console)

| Grade | Criteria | Phase 1 Gate Impact |
|---|---|---|
| `cosmetic` | Visible only on zoomed frame-by-frame inspection or slow-motion playback; unnoticeable during normal gameplay at viewing distance. | Acceptable in flow-only baseline; log for Phase 2 polish. |
| `noticeable` | Clearly visible in normal motion or peripheral HUD regions, slightly distracting, but does not obscure gameplay readability. | Expected for flow-only HUD/disocclusion; informs Phase 2 priority. |
| `blocking` | Severe double-imaging, illegible HUD/dialogue text, missing projectiles/hazards, or violent strobe/flicker that breaks playability. | Must be mitigated or gated before any non-experimental enablement. |

*(Every catalog entry below has `Measured grade: CONSOLE-PENDING` until executed on Cuphead and follow-up titles per `docs/tfx-phase1-console-check.md`.)*

---

## Catalog Entries

### 1. Ghosting on Fast Motion (`TFX-ART-01`)

- **Console status:** **CONSOLE-PENDING**
- **Measured grade:** `CONSOLE-PENDING` (`cosmetic` / `noticeable` / `blocking` — graded when measured on console)
- **Root cause in flow-only pipeline:**
  - The 8x8 block SAD optical flow pyramid (`ffx_opticalflow_compute_optical_flow_v5.h`) has a finite search radius (`SearchRadiusX/Y = 8` per pyramid level) and filters out noisy vectors via 3x3 median filtering + `FFX_LOCAL_SEARCH_FALLBACK`.
  - Fast projectiles, dashing characters, or rapid camera pans that exceed the tracked block displacement (or thin high-contrast sprites smaller than an 8x8 block whose motion differs from the surrounding background) fall back to zero/mismatched vectors, causing `TFX_FG_PASS_FRAME_INTERPOLATION` to blend `lerp(prevOf, currOf, 0.5)` at conflicting positions (double-image ghosting).
- **Expected manifestation on Cuphead (provisional target):**
  - Rapidly moving parry orbs, bullets, boss attacks, or Cuphead dash frames showing faint trailing/leading twin silhouettes on generated frames.
- **Detection method:**
  1. Capture a 60fps video or consecutive `tools/deploy.sh screenshot` sequence during a high-motion boss phase (run-and-gun scroll + dash + dense projectiles).
  2. Step frame-by-frame (or compare adjacent real/generated frame pairs) and locate fast-moving sprites whose screen displacement between real frames exceeds ~16 px at 720p.
  3. Inspect the generated (`N + 0.5`) frame for two semi-transparent copies at `prev` and `curr` coordinates instead of one solid sprite at midpoint `(prev + curr) / 2`, or quantify local luminance/edge SSIM drop around the sprite bounding box.
- **Evidence path (when captured):** `CONSOLE-PENDING` (attach cropped `prev` / `gen` / `curr` triplet)
- **Phase 2 Dispatch A & B (offline expectation — console grading still `CONSOLE-PENDING`):**
  - **Depth feed (Dispatch A):** Did **not** fix fast-motion ghosting (depth only selects exposed background across occlusion depth jumps; it does not extend the 8x8 block SAD search radius or stabilize sub-block sprites). No offline improvement on `TFX-ART-01`.
  - **HUD compositing (Dispatch A):** Did **not** fix world-object ghosting directly; when paired pre-HUD captures (`hud_pre_captured=1`) are used as optical-flow inputs, stationary corner HUD shapes are excluded from optical flow so nearby moving sprites avoid static-block contamination.
  - **Camera motion (Dispatch B — `src/trt/tfx_policy.h` + `src/trt/bridge_d3d.cpp` + `src/host/swapchain.cpp` + `src/trt/fsr3_fg/tfx_fg.hlsl`):**
    - *Fixed offline:* Whole-screen pans at normal play speed (`12 px/frame` horizontal scroll on `256x128` Lavapipe with smooth sky + textured ground + fence posts): global 3x3 consensus in `trt_gpu_derive_tfx_camera_from_of` recovered `mv=(12.00, 0.00) px` (`inliers=50%`, ignoring flat sky `(0,0)`), cutting full-frame midpoint MAE from `0.0443` (`max=0.718`, `ghost_px=9045`) down to `0.0000` (`max=0.000`, `ghost_px=0`), and interior MAE from `0.0458` (`ghost_px=8459`) down to `0.0000` (`ghost_px=0`). Eliminates smooth-region `(0,0)` dropouts, periodic texture alias outliers from `InterlockedMax`, and border-strip ghosting.
    - *Did not fix:* Independently moving non-camera fast objects (projectiles, dashes, boss limbs moving faster than local block search or smaller than 8x8 blocks), or non-translational scenes (split-screen/conflicting/rotating motion where consensus falls back honestly via `no-consensus` to per-pixel flow).
    - *What could get worse / trade-offs:* Introduces one synchronous `of_b[0]` staging readback (`160x90` `R32_UINT` at 720p) per interpolated frame on GPU; in scenes with strong multi-layer parallax scrolling at distinct speeds, locking global `camera_mv` to the dominant layer leaves secondary parallax layers dependent on local `errOf < errCam` selection.
  - **Phase 3 & Phase 4 Tuning (offline expectation — console grading still `CONSOLE-PENDING`):**
    - *Fixed offline:* Adaptive governor (`src/trt/tfx_policy.h`) now disables FG cleanly to ungenerated real frames (`STAGE_OFF`) before CPU/GPU stalls amplify ghosting or stutter (`headroom < 6.0 ms` / `< 3.0 ms` critical, `fg+fsr1 > 4.0 ms`, `guest_frame_ms > 35.5 ms` on 30fps targets) with `3000 ms` anti-flap cooldown (`>= 9.0 ms` headroom, `<= 3.2 ms` FG+FSR1 cost, `15`-frame recovery streak). Phase 4 also wired D3D11 guest GPU timestamp queries (`src/host/swapchain.cpp`) so headroom is measured live rather than forced, and stopped the pacer from throttling `60fps`-native `cap=0, sync=1` titles to 30fps before `"already-60fps"` fires.
    - *Did not fix:* Independent sub-8x8 fast projectiles/bullets, dashes, or non-translational object motion in flow-only titles (still limited by 8x8 block SAD optical flow).
    - *What could get worse / trade-offs:* When adaptive fallback trips under load, output drops cleanly from 60 to 30 real frames/sec (no ghosted partial frame, but visible cadence change until recovery after `>= 3000 ms`).
  - **Console status:** **CONSOLE-PENDING** (`docs/tfx-phase2-console-check.md`, `docs/tfx-phase3-console-check.md`).

---

### 2. Disocclusion Smear (`TFX-ART-02`)

- **Console status:** **CONSOLE-PENDING**
- **Measured grade:** `CONSOLE-PENDING` (`cosmetic` / `noticeable` / `blocking` — graded when measured on console)
- **Root cause in flow-only pipeline:**
  - Without a depth buffer (`ffx_frameinterpolation_disocclusion_mask.h` is unused in Phase 1), the generator cannot tell whether a foreground object moved across a background or whether background pixels were newly revealed behind it.
  - When a moving foreground sprite covers pixels in `prev_real` that become visible in `curr_real` (or vice versa), `SampleOpticalFlowMotionVectorField` leaves unclaimed regions (`!ofMv.bValid`) or carries foreground vectors across the boundary. `tfx_fg.hlsl` flags strong `prev != curr` mismatches with `fInpaint` and fills them via the 6-mip `TFX_FG_PASS_INPAINTING_PYRAMID` / `TFX_FG_PASS_INPAINTING` spatial blur, producing a characteristic soft smear halo along the trailing/leading edge.
- **Expected manifestation on Cuphead (provisional target):**
  - Soft smeared halo or stretched background-color smudge immediately behind large scrolling/jumping bosses, foreground parallax pillars, or Cuphead during fast horizontal movement.
- **Detection method:**
  1. Inspect regions immediately trailing large foreground silhouettes (bosses, foreground parallax layers) across high-contrast painted backgrounds.
  2. Look for blurred / low-frequency mip-smear bands of width proportional to the per-frame sprite displacement (`~1/2` to `1x` frame delta), especially where foreground and background have sharply differing colors.
  3. Compare edge gradient magnitude (Sobel/Laplacian energy) in the disoccluded wake on the generated frame vs. the adjacent real frames.
- **Evidence path (when captured):** `CONSOLE-PENDING` (attach cropped `prev` / `gen` / `curr` triplet)
- **Phase 2 Dispatch A & B (offline expectation — console grading still `CONSOLE-PENDING`):**
  - **Depth feed (Dispatch A — `src/trt/bridge_d3d.cpp` + `src/host/swapchain.cpp` + `src/trt/fsr3_fg/tfx_fg.hlsl`):**
    - *Fixed offline:* When the D3D11 bridge identifies a bound scene depth view (`OMSetRenderTargets:DSV`, standard-Z or reversed-Z via `depth_inverted`), `TFX_FG_PASS_FRAME_INTERPOLATION` compares reprojected `prev`/`curr` depth closeness and directly selects the farther (exposed background) sample with `fInpaint = 0` across foreground/background depth jumps. On the synthetic `256x128` Lavapipe scene, disocclusion wake MAE dropped from `0.1889` (flow-only) to `0.0000` (`wake_diff_px=0`), with `rev_vs_std_diff_px=0`. When no depth view is bound (or `tfx_disable_depth=1`), the pipeline falls back to Phase 1 flow-only disocclusion (`depth_fallback_flow_only=1`).
    - *Did not fix:* Depthless 2D render paths (`depth_fallback_flow_only=1`, e.g. 2D sprite games without a bound DSV), MSAA depth textures (logged as unsupported -> flow-only), or transparent/alpha-tested cutouts with depth writes off.
    - *What could get worse / trade-offs:* Dependent on a 15% relative closeness jump heuristic; unusual depth-buffer reuse without clear between passes could misclassify foreground vs background if depth-tested draws precede an unrelated pass.
  - **HUD compositing (Dispatch A):** Did **not** fix world disocclusion wakes; keeps static corner HUD edges from triggering spurious disocclusion smears into nearby world regions.
  - **Camera motion (Dispatch B):**
    - *Fixed offline:* Eliminates screen-perimeter disocclusion smear during whole-screen camera pans by extrapolating from the visible frame (`prevCam` / `currCam`) instead of triggering `!ofMv.bValid` mip-pyramid blur (`ghost_px` reduced to `0` across full `256x128` pan including borders). Guards `relSepHere` / `hereDiff` unwarped depth selection with `!usedCamera` so panning 3D depth boundaries do not revert to unshifted `(0,0)` pixels.
    - *Did not fix:* Disocclusion wakes behind independently moving foreground sprites over a depthless background (still relies on `fInpaint`).
    - *What could get worse / trade-offs:* None observed offline; `colorDiffCam > 0.18f` triggers mip inpainting slightly more conservatively than Dispatch A's `0.12f` when `usedCamera` hits an un-tracked depthless disocclusion.
  - **Phase 3 & Phase 4 Tuning (offline expectation — console grading still `CONSOLE-PENDING`):**
    - *Fixed offline:* Per-game profiles (`data/game-needs.json` `tfx_fg_depth` = `"flow-only"` for 2D Cuphead vs `"depth"` for 3D Risk of Rain 2) make depth expectation explicit in `<game>\.tiramisu\profile.json`, and adaptive fallback drops gracefully to ungenerated frames if DSV/FG passes push past the 4.0 ms total GPU budget.
    - *Did not fix:* Depthless 2D sprite wakes behind independently moving foreground sprites (Cuphead bosses/pillars without a scene DSV still rely on `fInpaint` mip pyramid).
    - *What could get worse / trade-offs:* Titles without a real bound DSV still emit `tfx: no depth view identified -> falling back to flow-only disocclusion` honestly; whether Risk of Rain 2 binds a single-sample DSV cleanly on Xbox remains `CONSOLE-PENDING`.
  - **Console status:** **CONSOLE-PENDING** (real-title grading on Xbox hardware has not run yet).

---

### 3. HUD / Text Smear (`TFX-ART-03`)

- **Console status:** **CONSOLE-PENDING**
- **Measured grade:** `CONSOLE-PENDING` (`cosmetic` / `noticeable` / `blocking` — graded when measured on console)
- **Root cause in flow-only pipeline:**
  - Phase 1 receives the final post-HUD backbuffer (`prev_real` and `curr_real`) with zero HUD-less separation (`GetHUDLessAttachedFactor() == 0`).
  - When dynamic world geometry (scrolling clouds, moving boss, screen shake) moves directly behind static corner HUD elements (Cuphead's HP card, Super Meter cards, coin counter, pause/dialogue text), 8x8 optical-flow blocks straddling the HUD boundary pick up the world's non-zero motion vector and warp/tear the static HUD pixels toward the midpoint. Conversely, when HUD elements animate (card flip, "READY! WALLOP!", damage flash), they can smear into the scene.
- **Expected manifestation on Cuphead (provisional target):**
  - Wobbly, doubled, or smeared edges on the bottom-left HP/Super cards, numeric counters, or floating world-space damage/announcer text whenever moving scenery or screen-shake passes behind them.
- **Detection method:**
  1. Crop fixed screen-space HUD bounding boxes (bottom-left HP/card cluster in Cuphead, plus title/dialogue text boxes) across consecutive real and generated frames while the camera scrolls or shakes behind the HUD.
  2. Compute pixel-wise absolute difference (`|gen - curr|`) inside the static HUD mask when HUD contents themselves did not change; any non-zero difference on static glyphs/icons indicates HUD warp/smear.
  3. Visually inspect text legibility on generated frames (flicker, bent strokes, or color bleed into glyphs).
- **Evidence path (when captured):** `CONSOLE-PENDING` (attach HUD crop comparison)
- **Phase 2 Dispatch A & B (offline expectation — console grading still `CONSOLE-PENDING`):**
  - **Depth feed (Dispatch A):** Did **not** fix HUD/text smear (UI normally draws late with depth testing off or unbound DSV).
  - **HUD compositing (Dispatch A — `src/trt/bridge_d3d.cpp` + `src/host/swapchain.cpp` + `src/trt/fsr3_fg/tfx_fg.hlsl`):**
    - *Fixed offline:* The context proxy detects late no-depth 2D UI quads via bounded scissor/viewport rects (`hud_rects`, `< 65%` target area) or triggers `capture_tfx_pre_hud()` before late fullscreen-viewport alpha-blended UI draws (`hud_pre_captured=1`). `TFX_FG_PASS_INPAINTING` copies detected HUD regions from the nearest real frame (`curr_real` by default, `hud_nearest=0`; `prev_real` if `hud_nearest=1`), achieving `curr_rect_diff_px=0`, `prev_rect_diff_px=0`, and `premask_diff_px=0` offline (`tfx_disable_hud=1` restores Phase 1 byte-for-byte).
    - *Did not fix:* Non-quad UI draws (e.g. 3-vertex fullscreen UI triangles), UI drawn to an intermediate target then composited without alpha blend, or UI drawn with depth testing enabled.
    - *What could get worse / trade-offs:* Any bounded late no-depth non-HUD effect quad (`< 65%` target area) misclassified as HUD will stay locked to `curr_real` (30Hz update) instead of interpolating to 60Hz; `hud_nearest=0` locks HUD pixels to `curr_real` (zero extra HUD latency, 30Hz HUD cadence while world runs at 60Hz).
  - **Camera motion (Dispatch B):** Did **not** fix HUD smear on its own (without HUD compositing, whole-frame camera compensation alone leaves unmasked static elements relying on an `errZero <= 0.02f` guard). With HUD compositing enabled, `trt_gpu_derive_tfx_camera_from_of` excludes `hud_rects` blocks from global MV estimation and preserves `hud_diff_px=0` during a `12 px` pan (`[pan + HUD] mv=(11.99,0.00)`, `hud_diff_px=0`, `bg_mae=0.0004`).
  - **Phase 3 & Phase 4 Tuning (offline expectation — console grading still `CONSOLE-PENDING`):**
    - *Fixed offline:* Opted-out 2D/60fps titles (`Celeste` and all `integer`-mode pixel-art titles in `data/game-needs.json`) and global default-off (`tfx_frame_gen=off`) stay strictly on the pre-TFX path (`diff_B=0`), eliminating any HUD/text alteration for titles that do not need FG. On adaptive fallback (`STAGE_OFF`), HUD returns directly to real uninterpolated pixels.
    - *Did not fix:* Real-title HUD draw classification edge cases (fullscreen 3-vertex triangle UI, pre-rendered UI targets composited without alpha blend, or depth-tested 3D diegetic HUDs) cannot be tuned without real console captures.
    - *What could get worse / trade-offs:* None beyond Dispatch A/B (`hud_nearest=0` locks detected HUD to 30Hz `curr_real` during active FG).
  - **Console status:** **CONSOLE-PENDING** (real-title HUD detection precision and visual grading on Xbox hardware remain unverified until console capture).

---

### 4. Edge Shimmer (`TFX-ART-04`)

- **Console status:** **CONSOLE-PENDING**
- **Measured grade:** `CONSOLE-PENDING` (`cosmetic` / `noticeable` / `blocking` — graded when measured on console)
- **Root cause in flow-only pipeline:**
  - Optical flow operates on 8x8 quantized integer pixel blocks (`TfxPackOfVec` / `LoadOpticalFlow`), and `tfx_fg.hlsl` uses a low sub-pixel threshold (`0.5 px`) before splatting into the motion vector field.
  - Sub-pixel parallax, fine hand-drawn ink outlines, film-grain/dither overlays (Cuphead's 1930s film grain & vignette pass!), or thin diagonal geometry can cause adjacent 8x8 blocks to alternate between `mv = 0` and `mv = +/-1 px` frame-to-frame.
  - Feeding a slightly jittered/bilinearly-resampled generated frame into Phase 0 FSR 1 (`EASU + RCAS` with `tfx_sharpness=80`) every second frame creates a 30Hz alternating sharpness/aliasing shimmer along thin edges and textured surfaces.
- **Expected manifestation on Cuphead (provisional target):**
  - Crawling or pulsing along thin ink outlines, distant background linework, and subtle high-frequency flicker from the film-grain post-process alternating between crisp real frames and bilinear-warped generated frames.
- **Detection method:**
  1. Capture a slow camera pan or slow idle animation scene (e.g., overworld walk or slow platform scroll) across 10+ consecutive frames (`real, gen, real, gen...`).
  2. Inspect high-frequency ink lines, thin fences/platforms, and textured walls for a 30Hz crisp/soft/shifted oscillation between odd (generated) and even (real) frames.
  3. Measure high-frequency temporal variance (frame-to-frame edge energy oscillation between `real -> gen` and `gen -> real` deltas) on thin edges.
- **Evidence path (when captured):** `CONSOLE-PENDING` (attach zoomed edge crops from `real`, `gen`, `real`)
- **Phase 2 Dispatch A & B (offline expectation — console grading still `CONSOLE-PENDING`):**
  - **Depth feed (Dispatch A):** Did **not** fix edge shimmer on fine lines, film grain, or sub-pixel parallax (depth selection removes mip-blur across foreground/background depth jumps, but does not remove bilinear resampling or 8x8 flow block quantization).
  - **HUD compositing (Dispatch A):** Fixed 30Hz edge shimmer inside detected static HUD regions (`diff_px=0` vs real frame), but did **not** fix edge shimmer on world artwork or backgrounds.
  - **Camera motion (Dispatch B):**
    - *Partially fixed offline (whole-frame pans):* Snapping per-block `int16x2` optical flow vectors within `1.5 px` of the dominant consensus (`mvDeltaPx <= 1.5f`) to a single uniform sub-pixel `tfxCameraMv` eliminates block-to-block ±1 px quantization shimmer on panning ink outlines, repeating fence geometry, and smooth gradients (`[pan 12px interior]`: `MAE=0.0000`, `ghost_px=0` vs Dispatch A `ghost_px=8459`).
    - *Did not fix:* Half-pixel bilinear softening at odd/fractional pan speeds (e.g., `9 px` -> `4.5 px` midpoint still bilinearly filters between adjacent texels before Phase 0 RCAS sharpening), 1930s film-grain/dither temporal noise (pixel-level stochastic noise cannot be stabilized by translation), or shimmer on locally deforming/rotating objects using per-pixel flow.
    - *What could get worse / trade-offs:* On multi-layer 2D parallax where a background/foreground layer differs from the dominant pan by `<= 1.5 px/frame`, snapping within `1.5 px` can pull the secondary parallax layer slightly toward the primary pan velocity.
  - **Phase 3 & Phase 4 Tuning (offline expectation — console grading still `CONSOLE-PENDING`):**
    - *Fixed offline:* Waitable CoreWindow pacing + Phase 4 VSync grid tolerance (`1.8 ms` window keeps `<= 1.8 ms` jitter with `0.000 ms` cumulative VSync phase drift across minor render spikes) prevents 30Hz/60Hz alternating presentation cadences from amplifying temporal shimmer into uneven frame-hold flicker. Pixel-art / `integer`-mode titles (`Celeste`, `Balatro`, `Dead Cells`, `HoloCure`, `Stardew Valley`, `Terraria`, `Undertale`, `Vampire Survivors`) explicitly opt out (`tfx_fg_enabled: false`).
    - *Did not fix:* Temporal grain oscillation (e.g. Cuphead 1930s film grain) and sub-pixel bilinear softening on single-frame flow-only interpolation without temporal history/jittered motion vectors (requires temporal anti-aliasing / FSR 4 Lite class path).
    - *What could get worse / trade-offs:* None observed offline; tightening `TRT_TFX_ADAPTIVE_OVERRUN_MS` to `35.5 ms` drops FG earlier if a guest runs slow enough to cause >2ms pacing judder.
  - **Console status:** **CONSOLE-PENDING** (`docs/tfx-phase2-console-check.md`, `docs/tfx-phase3-console-check.md`).

---

## Parked Items (Not Fixable Offline — Per Game)

| Title | Parked Item | Why Not Fixable Offline | Console Check Doc |
|---|---|---|---|
| **Cuphead** | `TFX-ART-01..04` severity grades (`cosmetic`/`noticeable`/`blocking`), 1930s film-grain 30Hz shimmer, fast projectile/boss ghosting, real HUD card pixel diff, Series S FG (`<= 3ms`) + total (`<= 4ms`) GPU timing, 30->60 TV pacing & input latency | Requires real Xbox Series S D3D11 execution, live Cuphead gameplay input by Ben on TV, portal screenshots, and Device Portal GPU/System Performance (`0.2.45.0` only had Phase 1; Phases 2–4 have not been deployed) | `docs/tfx-phase1-console-check.md`, `docs/tfx-phase2-console-check.md`, `docs/tfx-phase3-console-check.md` |
| **Risk of Rain 2** | Real DSV format/polarity identification (`D24S8` / `D32F` / reversed-Z), live `guest_gpu_ms` headroom measurements under combat waves, real adaptive disable/recovery transitions (`< 6ms` / `>= 9ms` after `3000ms`), `TFX-ART-01..04` 3D grading | Requires real 3D title running on Xbox Series S GPU with real `D3D11_QUERY_TIMESTAMP` hardware counters (Lavapipe offline uses synthetic frames and cannot replicate Series S GPU shader time or Unity combat load) | `docs/tfx-phase3-console-check.md` |
| **Celeste** | On-console verification that `tfx_frame_gen=auto` stays completely off (`0` generated frames) alongside `tfx_mode=integer` and FNA3D host path | Offline tests already prove `Celeste` profile opts out (`diff_B=0`); on-console TV visual parity check remains `CONSOLE-PENDING` | `docs/tfx-phase3-console-check.md` |
| **All titles (Series S / X hardware)** | Exact `fg_gpu_ms <= 3.0 ms` and `fg + fsr1 <= 4.0 ms` timing, waitable CoreWindow `SetMaximumFrameLatency(2)` behavior under Xbox DXGI compositor, `:9127` remote counters | Series S GPU shader occupancy, ESRAM/GDDR6 bandwidth, and Xbox compositor waitable behavior cannot be measured on Linux Lavapipe; `:9127` is optional (`NOT-AVAILABLE-REMOTELY` until active) | `docs/tfx-phase1-console-check.md`..`phase3` |

---

## Follow-Up Boundary

- **Phase 1 deliverable:** Measure and grade `TFX-ART-01`..`TFX-ART-04` honestly on the console (`CONSOLE-PENDING`). Do **not** hide failures with copy/passthrough fallbacks.
- **Phase 2–4 status (offline complete, console `CONSOLE-PENDING`):** Depth disocclusion, HUD compositing, camera-pan compensation, waitable pacing (`< 2 ms` offline + zero VSync grid drift on `<= 1.8 ms` overshoots), adaptive governor (`4.0 ms` FG+FSR1 cap, `35.5 ms` overrun, `3000 ms` anti-flap, `60fps` probe fix, real `guest_gpu_ms` query ring), and per-game profiles are wired and gated offline. Real-hardware grading on Series S (`docs/tfx-phase1-console-check.md`..`phase3`) remains `CONSOLE-PENDING`.
