# TFX Phase 1 — Flow-Only Frame Generation Artifact Catalog

Status: **Console verification pending** (all console severity gradings and screenshot captures remain `CONSOLE-PENDING` until the Phase 1 build is deployed via the Device Portal and the checks in `docs/tfx-phase1-console-check.md` are executed; `:9127` is NOT required and is never a blocker — Ben, 2026-12-07).

## Purpose & Baseline Scope

TFX Phase 1 runs AMD FidelityFX FSR 3.1 optical-flow frame generation at internal render resolution (`prev_real` + `curr_real` color frames ONLY — no game motion vectors, no depth buffer, no HUD-less backbuffer, and no camera/reset signals). Every generated midpoint frame (`t = 0.5`) is subsequently spatial-upscaled once by Phase 0 FSR 1 (`EASU + RCAS`).

Because Phase 1 is deliberately a **flow-only measurement baseline** (not a shippable end-user feature), it is expected to exhibit distinct visual artifact classes that motivate Phase 2 (game motion vectors / depth / HUD-less separation). This catalog defines each artifact class, why it happens in a flow-only pipeline, how to detect it during console captures, and the grading rubric applied once console screenshots are captured.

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

---

## Follow-Up Boundary

- **Phase 1 deliverable:** Measure and grade `TFX-ART-01`..`TFX-ART-04` honestly on the console (`CONSOLE-PENDING`). Do **not** hide failures with copy/passthrough fallbacks.
- **Phase 2 targets (informed by this catalog):** Game motion vectors, depth-assisted disocclusion mask (`ffx_frameinterpolation_disocclusion_mask.h`), and HUD-less separation directly address `TFX-ART-01`, `TFX-ART-02`, and `TFX-ART-03`.
