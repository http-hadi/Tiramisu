# TFX — FSR 4 Lite Future Design Document

> **STATUS: DESIGN DOCUMENT ONLY — NOT IMPLEMENTED / NOT AVAILABLE**
>
> Phase 4 of TFX 1.2 ("Mascarpone") writes **zero FSR 4 code**. FSR 4 Lite binaries and
> Xbox shaders are **NOT** included in Tiramisu and **cannot** be built or shipped today
> because AMD FidelityFX FSR 4 for Xbox is gated behind **registered Microsoft Xbox GDK /
> AMD NDA SDK access**. TFX 1.2 currently ships spatial **FSR 1 (EASU + RCAS, MIT)** +
> tuned **FSR 3.1 optical-flow frame interpolation (MIT, FidelityFX SDK 1.1.4)**.

---

## 1. Why FSR 4 Lite Is a Separate Future Track (Not TFX 1.2)

TFX 1.2's mission is spatial upscaling (FSR 1) + frame interpolation (FSR 3.1 optical
flow) on top of unmodified Windows PC D3D11 guests running inside Xbox Dev Mode (`0xB000`
UWP host):

```
TFX 1.2 (Current):
  guest low-res frame (unjittered, no guest MVs)
    -> Phase 1-4 optical-flow + optional depth closeness + pre-HUD FG
    -> FSR 1 (EASU + RCAS) spatial upscale
    -> Waitable paced present

TFX 2.x / Future (FSR 4 Lite):
  guest low-res frame + JITTER + DENSE PER-PIXEL MVs + LINEAR DEPTH + EXPOSURE + REACTIVE MASK
    -> FSR 4 Lite temporal ML/hybrid super-resolution (upscales FIRST across temporal history)
    -> Optional Optical Flow + Temporal/MV-assisted Frame Generation
    -> Waitable paced present
```

Notice the **pipeline-order and input contract shift**:
- Spatial FSR 1 needs only 1 unjittered low-res color surface (`srv`).
- Temporal FSR 4 Lite needs multi-frame history **in temporal jittered low-res space** with **dense per-pixel motion vectors**, **calibrated linear depth**, **sub-pixel jitter offsets**, **pre-exposure / auto-exposure**, and **reactive + transparency masks**. Without those inputs, any temporal upscaler trails, shimmers, or smudges worse than FSR 1.

---

## 2. Hard Requirement & Blocker: Registered Xbox GDK Access

Unlike FSR 1 (`src/trt/fsr1/`, MIT) and FSR 3.1 optical-flow FG (`src/trt/fsr3_fg/`, MIT),
**FSR 4 and FSR 4 Lite are NOT MIT-vendored in Tiramisu**:

1. **SDK & Binary Distribution Blocker (GDK-BLOCKED):**
   - Official AMD FidelityFX FSR 4 Xbox libraries, precompiled shader/weight blobs, and
     Xbox platform backends ship exclusively through the **registered Xbox GDK / AMD
     partner distribution channel**, not public MIT headers.
   - Packaging/redistributing proprietary GDK libraries inside a public UWP `.msix` or
     repo also depends on GDK licensing/distribution terms.
2. **Hardware Architecture Constraint (`docs/console-type.md`, GDK-BLOCKED verification):**
   - **Xbox Series X / Series S**: AMD **RDNA 2** GPUs (`Zen 2` SoC). RDNA 2 has Wave32/Wave64
     and standard scalar/vector VALU, plus `dot4`-style packed ops depending on GDK DXIL
     compilation, **NOT** RDNA 3 `WMMA` or RDNA 4 native FP8 matrix instructions.
   - Therefore full RDNA 4 FP8 FSR 4 cannot run on Series X/S; Microsoft/AMD's Xbox path
     requires **FSR 4 Lite** (reduced/INT8 wave or hybrid analytical-ML kernel compiled
     for **RDNA 2**). Exact shader targets, memory footprint, and ms cost on Series S RDNA 2
     cannot be measured offline and are **GDK-BLOCKED**.
   - **Xbox One / One S (GCN 1.1) and Xbox One X (GCN 4.0 Polaris)**: lack modern Wave
     DP4a/ML acceleration entirely. Any future FSR 4 Lite build **must keep spatial FSR 1
     active as automatic capability fallback** on One-family consoles (and whenever Series S
     headroom is insufficient).
3. **Runtime API Gap (`D3D12 / SM6.x` vs `D3D11 / SM5.0`, partially unblocked):**
   - FidelityFX FSR 4 / FSR 4 Lite SDK expects **D3D12** + **Shader Model 6.x (`dxil`)**.
   - Tiramisu's current active swapchain & TFX compute path (`src/host/swapchain.cpp`) uses
     **D3D11 (`Feature Level 0xB000`)** with **`cs_5_0` bytecode (`d3dcompiler`)**.
   - `src/trt/bridge_d3d12.cpp` records D3D12 API stubs on host test builds, while on
     console D3D12 apps currently pass through to system `d3d12.dll` (`docs/console-validation.md`)
     with no host swapchain TFX pass yet.
   - `g_d3d12_device` already exists in `src/host/swapchain.cpp` alongside D3D11on12 /
     D3D12 shared handles, providing a concrete future interop point once GDK DXIL/D3D12
     compute dispatch is permitted.

---

## 3. Input Contract: What Phase 2–4 Already Built vs What Is Still Missing

### Summary Matrix

| Input / Capability | Already Built in TFX Phase 2–4 | Still Missing for FSR 4 Lite | Blocked on GDK? |
|---|---|---|---|
| **Color input** | Pre-HUD capture (`capture_tfx_pre_hud()` in `swapchain.cpp` + `bridge_d3d.cpp`) cleanly isolates world color from late UI | Anti-aliased vs post-tone-map split (game bloom/grain/CA after scene render degrades temporal reprojection if not hooked earlier) | **No** (bridge work) |
| **Depth buffer** | `OMSetRenderTargets` DSV ranking & heuristic in `bridge_d3d.cpp` + `tfx_policy.h`; typeless copy (`D24S8`/`D32F`/`D16` -> `R24_X8`/`R32_FLOAT`/`R16_UNORM`); Std-Z vs Reversed-Z auto-voting; honest MSAA rejection | MSAA depth resolve (`Count > 1` -> single-sample depth texture) instead of falling back to `flow-only` | **No** (bridge work) |
| **Camera projection & depth linearization** | Reserved cbuffer fields in `trt_tfx_fg_cb_fi` / `cbFI`: `camera_near`, `camera_far`, `device_to_view_depth[4]`, `tan_half_fov`, `camera_enabled` | Values are currently static defaults (`0.1f`, `1000.0f`, `0.5f`); needs real per-frame projection matrix extraction (e.g. from guest VS/PS cbuffers) for true view-space Z and FOV | **No** (bridge + heuristic work) |
| **Motion vectors** | Sparse `8x8` host Optical Flow MVs (`tfx_fg.hlsl`) + 1 global 2D camera pan estimate (`trt_gpu_derive_tfx_camera_from_of`) | **Dense per-pixel 2D velocity RTV** capture from guest (Unity/UE4/5) OR **static-world depth + `PrevViewProj * invViewProj` reprojection** synthesis; needs `motion_vector_scale[2]` calibration per engine | **No** (major bridge research) |
| **Sub-pixel jitter** | Reserved `cb.jitter[2]` in `trt_tfx_fg_cb_fi` / `cbFI` | Currently hardcoded `{0.0f, 0.0f}`; guests render **unjittered** frames. Needs native jitter capture or opt-in VS projection-matrix `[2][0]/[2][1]` jitter injection + pre-HUD un-jitter/isolation | **No** (high compat risk; per-engine) |
| **Exposure / HDR luminance** | Reserved `min_max_luminance[2]`, `back_buffer_transfer_function`, swapchain format inspection | Currently fixed `{0.0f, 1.0f}`; needs GPU luminance reduction / auto-exposure `preExposure` pass before temporal ML ingestion | **No** (host HLSL work) |
| **Reactive & transparency masks** | `capture_tfx_pre_hud()` separates un-depthed late HUD draws from scene draws | Per-pixel **Reactive Mask** (additive/alpha particles, foliage, fire, water) & **Transparency/Composition Mask** derived from draw state diffs (`BlendState` + zero-depth-write draws vs opaque pass) | **No** (bridge draw-hook work) |
| **Host GPU timing & headroom guard** | Phase 4 D3D11 disjoint/timestamp ring (`tfx_timing_ring` + `guest_slots` in `swapchain.cpp`) + adaptive disable/hysteresis in `tfx_policy.h` | Multi-stage budget telemetry across FSR 4 Lite ML pass + D3D12 sync overhead + temporal history VRAM accounting in `trt_tfx_memory_budget` | **Partially** (policy prep: No; real ms numbers: **Yes**) |
| **FSR 4 Lite runtime & shaders** | None (intentionally omitted in Phase 4) | `ffx_fsr4` headers, Xbox RDNA 2 Lite shader permutations / weights, DXIL D3D12 compute bridge, GDK feature capability probe | **YES (HARD BLOCKER)** |

---

## 4. Deep Dive on Missing Technical Paths

### 4.1 Motion-Vector Path from the Guest Bridge
Optical flow alone cannot recover tiny sub-pixel edges, rotating props, or fast camera rotations needed for FSR 4 temporal accumulation. Because Tiramisu sits inside the Win32/D3D11 HLE boundary (`src/trt/bridge_d3d.cpp`) rather than game source code, obtaining MVs requires a **two-tier strategy**:

1. **Tier 1 — Native Guest Velocity Target Hook (Best Quality):**
   - Engines like Unity HDRP/URP (optional motion vector pass) and Unreal Engine (`Velocity` GBuffer `R16G16_UNORM` / `R16G16_FLOAT`) already render per-pixel object+camera motion when TAA/FSR is enabled in game settings.
   - Extend `bridge_d3d.cpp` RTV/PSO tracking (`trt_tfx_dsv_probe` pattern) to detect `2-channel float/snorm/unorm` screen-sized RTVs written between opaque geometry and post-processing, infer encoding bias/scale (`[-1,1]` NDC vs `[0,1]` UV vs pixel delta), and copy the surviving velocity texture alongside color + depth before `capture_tfx_pre_hud()`.
   - When an engine only emits motion vectors if TAA/DLSS/FSR2 is enabled, future NVAPI/AMDX/DLSS-shim or engine-CVar hints could advertise motion-vector support **only when explicitly safe**.

2. **Tier 2 — Depth + Camera Matrix Reprojection Fallback (Static Scene MVs):**
   - For games with a valid scene DSV (`tfx_fg_depth = "depth"`) that emit NO velocity RTV (e.g. Risk of Rain 2 in forward/deferred D3D11 without motion pass):
     - Inspect bound `VS`/`PS` constant buffers around top scene draw calls to identify candidate `float4x4` projection and view-projection matrices (via determinant/orthogonality/projection invariants `[2][3] != 0` or `[3][3] == 0`).
     - Reconstruct `currClipPos(uv, depth)` -> `worldPos` via `invCurrViewProj` -> `prevClipPos` via `prevViewProj` in a compute shader, producing dense static-world motion vectors.
     - Cross-check with host `8x8` optical flow (`tfx_fg.hlsl`): large residuals between reprojected static MV and optical-flow MV mark **dynamic objects/characters** so FSR 4's reactive/disocclusion logic resets history on moving silhouettes instead of smearing them.

### 4.2 Sub-Pixel Jittered Color Input
Temporal upscalers rely on shifting sample locations each frame by a low-discrepancy sequence (typically Halton(2, 3) scaled by `(1 / renderWidth, 1 / renderHeight)`).
- **If the game already jitters** (native TAA enabled): extract jitter from the projection matrix's `[2][0]` / `[2][1]` translation terms each frame (difference from centered projection) and pass directly into `jitterOffset`.
- **If the game does NOT jitter**:
  - Attempting blind constant-buffer mutation across arbitrary DX11 shaders risks jittering UI, shadow cascades, or skyboxes differently from opaque meshes unless filtered strictly by scene draw heuristic + DSV binding (`bridge_d3d.cpp`).
  - Therefore, unjittered games **must treat projection-matrix jitter injection as strictly per-game opt-in** in `data/game-needs.json` (verified per engine/title), with **automatic spatial fallback to FSR 1** when a reliable jitter source is absent.

### 4.3 Depth, Exposure, and Reactive/Transparency Masks
- **What Phase 2 ALREADY solved for FSR 4 Lite:**
  - `bridge_d3d.cpp` already scores candidate DSVs by draw-count, resolution match to `g_guest_backbuffer`, clear behavior, and Z-direction (`reversed_z_votes` vs `std_z_votes`), plus manages typeless resource views (`srv_depth`) cleanly without crashing UWP D3D11.
  - `capture_tfx_pre_hud()` already cleanly separates post-world UI overlays so HUD text stays razor sharp (`HUD diff_px == 0` offline).
- **What Phase 5+ (pre-GDK / post-TFX-1.2) must add around that foundation:**
  - **Real `camera_near` / `camera_far` / `tan_half_fov`:** derive from the captured projection matrix `[2][2], [3][2]` and `[1][1]` instead of hardcoded defaults.
  - **Reactive Mask pass:** during `DrawIndexed`/`Draw` on the scene RTV, tag draws with active alpha blending (`SrcAlpha`/`One` particle systems, effects) or `DepthWriteMask == ZERO` that occur **after** opaque depth writes and **before** `capture_tfx_pre_hud()`, rendering their mask footprint (or color luminance delta vs opaque copy) into a lightweight `R8_UNORM` reactive surface.
  - **Pre-Exposure / Luminance pass:** compute log-average scene luminance in SM5.0/SM6.x over pre-HUD color so `min_max_luminance` and `preExposure` track real scene brightness across bright/dark transitions.

### 4.4 Series S Hardware & Memory Envelope
- **Target Latency & Frame Time (`docs/console-type.md`, THE BAR):**
  - TFX 1.2 bar is `<= 3.0ms` FG and `<= 4.0ms` combined FG + FSR 1 at 720p internal on Series S.
  - Because FSR 4 Lite ML super-resolution is substantially heavier per pixel than FSR 1 EASU+RCAS (`~0.5–1.0ms`), running **both** FSR 4 Lite AND FG on Series S at 720p->1080p/1440p could exceed a `16.67ms` (60fps output) total GPU budget in GPU-heavy games.
  - Therefore, FSR 4 Lite must reuse Phase 3/4's `tfx_timing_ring` + `trt_tfx_adaptive` governor so:
    1. If **FSR 4 Lite + FG** exceeds adaptive budget (e.g. `> 5.5ms` or `guest_gpu_ms` headroom `< 6.0ms`), **drop FG or downgrade upscaler automatically back to FSR 1** with hysteresis (zero flapping).
    2. Budget history textures explicitly inside `trt_tfx_memory_budget` against Dev Mode console memory headroom (`docs/console-type.md`).

---

## 5. Clear Work Split: Blocked on GDK vs Unblocked Prep

### GDK-Blocked (Cannot Build / Test / Claim Until Microsoft Xbox GDK + AMD SDK Access Is Obtained)
- Acquiring and integrating `ffx_fsr4` / FSR 4 Lite Xbox SDK headers, binaries, weights, and DXIL compute shaders.
- Confirming exact Series S / Series X RDNA 2 instruction paths (Wave32 DP4a / ML weights vs analytical hybrid) and real GPU frame time (`ms`) on console hardware.
- Licensing review for bundling/distributing GDK FSR 4 Lite components in Tiramisu builds.

### Unblocked Prep (Safe Research & Scaffolding Only After TFX 1.2 Ships & Console Verifies Green)
1. Guest projection-matrix constant-buffer detector (`ViewProj` / `PrevViewProj` / `camera_near` / `camera_far` / `tan_half_fov`) in `src/trt/bridge_d3d.cpp`.
2. Reprojected static-scene MV compute prototype (`invCurrViewProj * prevViewProj`) cross-checked against Phase 2 optical flow for moving-object disocclusion.
3. Alpha-blended draw **Reactive Mask** + **Auto-Exposure luminance** helper passes feeding `trt_tfx_fg_cb_fi` / future upscaler descriptors.
4. MSAA DSV resolve pass (replacing MSAA rejection with resolved single-sample depth).
5. D3D11 <-> D3D12 host compute interop path (`g_d3d12_device` + shared handles) so DXIL-only upscalers can execute from D3D11 guest captures without rewriting every host path at once.
6. Offline temporal IQ benchmark (static edge stability, sub-pixel shimmer, disocclusion trail MAE, particle ghost count) against synthetic jittered/velocity ground-truth fixtures.

---

## 6. Exit Gate Before Starting FSR 4 Lite Implementation
1. **TFX 1.2 (Phases 1–4) must be console-verified green first** on real Xbox hardware (App log, telemetry clean, live TV screenshots passing HUD diff / pan / latency / frame-time bars).
2. **Registered Xbox GDK + FSR 4 Lite SDK drop** must be obtained and license-cleared.
3. Until both are true, **FSR 1 + FSR 3.1 FG remains TFX's active shipping pipeline**, and FSR 4 Lite stays design-only.
