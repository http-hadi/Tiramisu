// tiramisu/src/trt/tfx_policy.h
// TFX (Tiramisu Flux) Phase 0 spatial upscaling policy, resolution override,
// mode selection, memory budget estimator, and AMD FSR 1 constant setup.
//
// Pure header-only logic shared by bridge_d3d.cpp, swapchain.cpp, settings.cpp,
// engine_synthesizer.cpp, and the offline test suites.
//
// Spatial upscaling powered by AMD FidelityFX Super Resolution 1 (EASU + RCAS),
// MIT License (src/trt/fsr1/ffx_a.h, src/trt/fsr1/ffx_fsr1.h).
#ifndef TIRAMISU_TFX_POLICY_H
#define TIRAMISU_TFX_POLICY_H

#include "trt.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wignored-qualifiers"
#  pragma clang diagnostic ignored "-Wunused-function"
#  pragma clang diagnostic ignored "-Wunused-parameter"
#endif
#ifndef A_CPU
#  define A_CPU 1
#endif
#if !defined(_MSC_VER) && !defined(A_GCC)
#  define A_GCC 1
#endif
#include "fsr1/ffx_a.h"
#include "fsr1/ffx_fsr1.h"
#if defined(__clang__)
#  pragma clang diagnostic pop
#endif

enum trt_tfx_mode_kind {
  TRT_TFX_MODE_AUTO = 0,     // EASU+RCAS when upscaling; RCAS-only at native res
  TRT_TFX_MODE_FSR1 = 1,     // EASU+RCAS (or RCAS-only if internal >= display)
  TRT_TFX_MODE_INTEGER = 2,  // Nearest-neighbor integer scaling (pixel-art games)
  TRT_TFX_MODE_RCAS = 3,     // RCAS sharpening only at native resolution
};

enum trt_tfx_pass_kind {
  TRT_TFX_PASS_NONE = 0,       // Off (byte-for-byte legacy path)
  TRT_TFX_PASS_EASU_RCAS = 1,  // EASU (internal -> display) + RCAS (display -> display)
  TRT_TFX_PASS_INTEGER = 2,    // Centered integer nearest-neighbor scale
  TRT_TFX_PASS_RCAS_ONLY = 3,  // Single-pass RCAS at native resolution
};

enum trt_tfx_fg_stage {
  TRT_TFX_FG_STAGE_OFF = 0,         // Phase 0 spatial-only present (single real frame)
  TRT_TFX_FG_STAGE_INTERPOLATE = 1, // Phase 1 generate in-between frame (prev + curr -> low res) + upscale
  TRT_TFX_FG_STAGE_COMMIT_REAL = 2, // Phase 1 commit real frame to history + prepare luma + upscale
};

constexpr u32 TRT_TFX_MAX_HUD_RECTS = 8u;

struct trt_tfx_config {
  bool enabled = false;
  int mode = TRT_TFX_MODE_AUTO;
  u32 internal_width = 1280;
  u32 internal_height = 720;
  int sharpness = 80;  // 0..100 (80 -> 0.20 stops AMD default attenuation)
  // Gate for Phase 1 FSR 3.1 optical-flow frame generation (on by default when
  // enabled == true; set disable_frame_gen = true to run Phase 0 spatial only).
  bool disable_frame_gen = false;
  // Phase 2 Dispatch A/B gates (on by default when FG is active; set true to
  // force flow-only, skip HUD compositing, or disable global camera compensation).
  bool disable_depth = false;
  bool disable_hud = false;
  bool disable_camera = false;
};

struct trt_tfx_render_size {
  u32 width = 0;
  u32 height = 0;
  bool overridden = false;
};

struct trt_tfx_pass_plan {
  int pass = TRT_TFX_PASS_NONE;
  u32 src_width = 0;
  u32 src_height = 0;
  u32 dst_width = 0;
  u32 dst_height = 0;
  u32 integer_scale = 1;
  u32 viewport_x = 0;
  u32 viewport_y = 0;
  u32 viewport_width = 0;
  u32 viewport_height = 0;
  float rcas_stops = 0.2f;
  u32 easu_const0[4] = {};
  u32 easu_const1[4] = {};
  u32 easu_const2[4] = {};
  u32 easu_const3[4] = {};
  u32 rcas_const0[4] = {};
};

struct trt_tfx_memory_budget {
  u64 guest_backbuffer_bytes = 0;   // internal render target (low res)
  u64 guest_resolve_bytes = 0;      // MSAA resolve target (if sample_count > 1)
  u64 easu_intermediate_bytes = 0;  // display-res RT between EASU and RCAS
  u64 rcas_src_copy_bytes = 0;      // display-res SRV copy if source lacked SRV flag
  u64 cbuffer_bytes = 0;            // constant buffer (padded to 16 bytes)
  // Phase 1 FSR 3.1 optical-flow frame generation buffers (all at internal res):
  u64 fg_history_frames_bytes = 0;  // prev_real + fi_raw + gen_tex (3 x src * bpp)
  u64 fg_luma_pyramid_bytes = 0;    // 2 x R8_UINT luma pyramids (levels 0..N-1)
  u64 fg_optical_flow_bytes = 0;    // 2 x R32_UINT 8x8 OF pyramids + SCD histograms (18.5 KB)
  u64 fg_vector_field_bytes = 0;    // 2 x R32_UINT OF MV fields + 6-mip RGBA16F inpaint pyr
  u64 fg_cbuffer_bytes = 0;         // cbOF (32) + cbOF_SPD (32) + cbFI (192) + cbFI_SPD (16)
  u64 fg_depth_bytes = 0;           // Phase 2: prev_depth + curr_depth_copy (if depth enabled)
  u64 fg_hud_bytes = 0;             // Phase 2: hud_mask/pre_hud + cbFI_HUD (if HUD enabled)
  u64 fg_total_bytes = 0;           // sum of fg_* generator buffers
  u64 total_bytes = 0;
};

static inline int trt_tfx_mode_from_string(const char* name) {
  if (!name || !name[0]) return TRT_TFX_MODE_AUTO;
  if (strcmp(name, "fsr1") == 0) return TRT_TFX_MODE_FSR1;
  if (strcmp(name, "integer") == 0) return TRT_TFX_MODE_INTEGER;
  if (strcmp(name, "rcas") == 0) return TRT_TFX_MODE_RCAS;
  return TRT_TFX_MODE_AUTO;
}

static inline const char* trt_tfx_mode_name(int mode) {
  switch (mode) {
    case TRT_TFX_MODE_FSR1: return "fsr1";
    case TRT_TFX_MODE_INTEGER: return "integer";
    case TRT_TFX_MODE_RCAS: return "rcas";
    case TRT_TFX_MODE_AUTO:
    default: return "auto";
  }
}

static inline const char* trt_tfx_pass_name(int pass) {
  switch (pass) {
    case TRT_TFX_PASS_EASU_RCAS: return "easu+rcas";
    case TRT_TFX_PASS_INTEGER: return "integer";
    case TRT_TFX_PASS_RCAS_ONLY: return "rcas-only";
    case TRT_TFX_PASS_NONE:
    default: return "off";
  }
}

static inline float trt_tfx_sharpness_to_stops(int sharpness) {
  if (sharpness < 0) sharpness = 0;
  if (sharpness > 100) sharpness = 100;
  // 100 -> 0.0 stops (max sharpness), 80 -> 0.2 stops (AMD recommended), 0 -> 1.0 stops.
  return static_cast<float>(100 - sharpness) * 0.01f;
}

// Compute the internal render resolution for a swapchain request.
// When TFX is disabled, returns {guest_req_w, guest_req_h, false} unchanged.
static inline trt_tfx_render_size trt_tfx_resolve_render_size(
    const trt_tfx_config& cfg, u32 guest_req_w, u32 guest_req_h,
    u32 display_w, u32 display_h) {
  if (!cfg.enabled) {
    return {guest_req_w, guest_req_h, false};
  }
  const u32 disp_w = display_w ? display_w : 1280u;
  const u32 disp_h = display_h ? display_h : 720u;
  u32 base_w = guest_req_w ? guest_req_w : disp_w;
  u32 base_h = guest_req_h ? guest_req_h : disp_h;

  // RCAS-only mode leaves the guest at native/requested resolution.
  if (cfg.mode == TRT_TFX_MODE_RCAS) {
    return {base_w, base_h, false};
  }

  // Per-game internal resolution cap (default 1280x720). If 0x0, keep guest's size.
  if (cfg.internal_width == 0 || cfg.internal_height == 0) {
    return {base_w, base_h, false};
  }

  const u32 max_w = cfg.internal_width < disp_w ? cfg.internal_width : disp_w;
  const u32 max_h = cfg.internal_height < disp_h ? cfg.internal_height : disp_h;
  if (base_w <= max_w && base_h <= max_h) {
    // Already at or below target internal res (e.g. 640x360 pixel-art): preserve it.
    return {base_w, base_h, false};
  }

  // Fit inside max_w x max_h while preserving aspect ratio (rounded to even pixels).
  const u64 lhs = static_cast<u64>(base_w) * static_cast<u64>(max_h);
  const u64 rhs = static_cast<u64>(max_w) * static_cast<u64>(base_h);
  u32 out_w = max_w;
  u32 out_h = max_h;
  if (lhs > rhs) {
    out_w = max_w;
    out_h = static_cast<u32>((static_cast<u64>(base_h) * max_w + base_w / 2u) / base_w);
  } else if (lhs < rhs) {
    out_h = max_h;
    out_w = static_cast<u32>((static_cast<u64>(base_w) * max_h + base_h / 2u) / base_h);
  }
  out_w = (out_w + 1u) & ~1u;
  out_h = (out_h + 1u) & ~1u;
  if (out_w < 320u) out_w = 320u;
  if (out_h < 180u) out_h = 180u;
  return {out_w, out_h, out_w != base_w || out_h != base_h};
}

// Select which TFX shader pass(es) to execute and populate AMD FSR 1 constants.
static inline trt_tfx_pass_plan trt_tfx_select_pass(
    const trt_tfx_config& cfg, u32 src_w, u32 src_h, u32 dst_w, u32 dst_h) {
  trt_tfx_pass_plan plan{};
  plan.src_width = src_w;
  plan.src_height = src_h;
  plan.dst_width = dst_w;
  plan.dst_height = dst_h;
  plan.rcas_stops = trt_tfx_sharpness_to_stops(cfg.sharpness);

  if (!cfg.enabled || !src_w || !src_h || !dst_w || !dst_h) {
    plan.pass = TRT_TFX_PASS_NONE;
    return plan;
  }

  // Populate RCAS constant once (shared by EASU+RCAS and RCAS-only).
  FsrRcasCon(plan.rcas_const0, static_cast<AF1>(plan.rcas_stops));

  // Explicit RCAS or auto/fsr1 at native (1:1) resolution.
  if (src_w == dst_w && src_h == dst_h) {
    plan.pass = TRT_TFX_PASS_RCAS_ONLY;
    plan.viewport_width = dst_w;
    plan.viewport_height = dst_h;
    return plan;
  }

  if (cfg.mode == TRT_TFX_MODE_INTEGER) {
    const u32 sx = dst_w / src_w;
    const u32 sy = dst_h / src_h;
    const u32 scale = sx < sy ? sx : sy;
    if (scale >= 1u) {
      plan.pass = TRT_TFX_PASS_INTEGER;
      plan.integer_scale = scale;
      plan.viewport_width = src_w * scale;
      plan.viewport_height = src_h * scale;
      plan.viewport_x = (dst_w - plan.viewport_width) / 2u;
      plan.viewport_y = (dst_h - plan.viewport_height) / 2u;
      return plan;
    }
  }

  if (src_w > dst_w && src_h > dst_h) {
    // Supersampled / higher-than-display guest: run EASU (1:1/downscale) + RCAS
    // or direct EASU+RCAS to target display.
  }

  plan.pass = TRT_TFX_PASS_EASU_RCAS;
  plan.viewport_width = dst_w;
  plan.viewport_height = dst_h;
  FsrEasuCon(plan.easu_const0, plan.easu_const1, plan.easu_const2, plan.easu_const3,
             static_cast<AF1>(src_w), static_cast<AF1>(src_h),
             static_cast<AF1>(src_w), static_cast<AF1>(src_h),
             static_cast<AF1>(dst_w), static_cast<AF1>(dst_h));
  return plan;
}

static inline bool trt_tfx_is_depth_format(u32 dxgi_fmt) {
  switch (dxgi_fmt) {
    case 19u:  // DXGI_FORMAT_R32G8X24_TYPELESS
    case 20u:  // DXGI_FORMAT_D32_FLOAT_S8X24_UINT
    case 21u:  // DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS
    case 39u:  // DXGI_FORMAT_R32_TYPELESS
    case 40u:  // DXGI_FORMAT_D32_FLOAT
    case 44u:  // DXGI_FORMAT_R24G8_TYPELESS
    case 45u:  // DXGI_FORMAT_D24_UNORM_S8_UINT
    case 46u:  // DXGI_FORMAT_R24_UNORM_X8_TYPELESS
    case 54u:  // DXGI_FORMAT_R16_TYPELESS
    case 55u:  // DXGI_FORMAT_D16_UNORM
      return true;
    default:
      return false;
  }
}

static inline bool trt_tfx_depth_is_typeless(u32 dxgi_fmt) {
  return dxgi_fmt == 19u || dxgi_fmt == 39u || dxgi_fmt == 44u || dxgi_fmt == 54u;
}

static inline const char* trt_tfx_depth_format_name(u32 dxgi_fmt) {
  switch (dxgi_fmt) {
    case 19u: return "R32G8X24_TYPELESS";
    case 20u: return "D32_FLOAT_S8X24_UINT";
    case 21u: return "R32_FLOAT_X8X24_TYPELESS";
    case 39u: return "R32_TYPELESS";
    case 40u: return "D32_FLOAT";
    case 41u: return "R32_FLOAT";
    case 44u: return "R24G8_TYPELESS";
    case 45u: return "D24_UNORM_S8_UINT";
    case 46u: return "R24_UNORM_X8_TYPELESS";
    case 54u: return "R16_TYPELESS";
    case 55u: return "D16_UNORM";
    case 56u: return "R16_UNORM";
    case 0u: return "UNKNOWN";
    default: return "OTHER";
  }
}

static inline bool trt_tfx_depth_copy_and_srv_formats(u32 dxgi_fmt,
                                                      u32* out_tex_fmt,
                                                      u32* out_srv_fmt) {
  u32 tex = 0u, srv = 0u;
  switch (dxgi_fmt) {
    case 19u:
    case 20u:
    case 21u:
      tex = 19u;  // DXGI_FORMAT_R32G8X24_TYPELESS
      srv = 21u;  // DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS
      break;
    case 39u:
    case 40u:
    case 41u:
      tex = 39u;  // DXGI_FORMAT_R32_TYPELESS
      srv = 41u;  // DXGI_FORMAT_R32_FLOAT
      break;
    case 44u:
    case 45u:
    case 46u:
      tex = 44u;  // DXGI_FORMAT_R24G8_TYPELESS
      srv = 46u;  // DXGI_FORMAT_R24_UNORM_X8_TYPELESS
      break;
    case 54u:
    case 55u:
    case 56u:
      tex = 54u;  // DXGI_FORMAT_R16_TYPELESS
      srv = 56u;  // DXGI_FORMAT_R16_UNORM
      break;
    default:
      return false;
  }
  if (out_tex_fmt) *out_tex_fmt = tex;
  if (out_srv_fmt) *out_srv_fmt = srv;
  return true;
}

// Number of optical flow pyramid levels (1..7) where coarsest luma level stays >= 8x8.
static inline bool trt_tfx_fg_active(const trt_tfx_config& cfg) {
  return cfg.enabled && !cfg.disable_frame_gen;
}

static inline u32 trt_tfx_fg_pyramid_levels(u32 src_w, u32 src_h) {
  u32 levels = 1u;
  while (levels < 7u) {
    const u32 lw = src_w >> levels;
    const u32 lh = src_h >> levels;
    if (lw < 8u || lh < 8u) break;
    ++levels;
  }
  return levels;
}

// Compute exact dimension for optical-flow/luma pyramid level (>= 1).
static inline u32 trt_tfx_fg_level_dim(u32 base, u32 level) {
  const u32 d = base >> level;
  return d > 1u ? d : 1u;
}

// Exact constant-buffer layouts matching src/trt/fsr3_fg/tfx_fg.hlsl.
struct trt_tfx_fg_cb_of {
  i32 width;
  i32 height;
  u32 pyramid_level;
  u32 pyramid_level_count;
  u32 frame_index;
  u32 transfer_function;
  float min_luminance;
  float max_luminance;
};
static_assert(sizeof(trt_tfx_fg_cb_of) == 32, "cbOF must be 32 bytes");

struct trt_tfx_fg_cb_of_spd {
  u32 mips;
  u32 num_work_groups;
  u32 wg_offset_x;
  u32 wg_offset_y;
  u32 num_wg_of_pyr;
  u32 pad0;
  u32 pad1;
  u32 pad2;
};
static_assert(sizeof(trt_tfx_fg_cb_of_spd) == 32, "cbOF_SPD must be 32 bytes");

struct trt_tfx_fg_cb_fi {
  i32 render_size[2];
  i32 display_size[2];
  float display_size_rcp[2];
  float camera_near;
  float camera_far;
  i32 upscaler_target_size[2];
  i32 mode;
  i32 reset;
  float device_to_view_depth[4];
  float delta_time;
  i32 hudless_attached_factor;
  i32 distortion_field_size[2];
  float optical_flow_scale[2];
  i32 optical_flow_block_size;
  u32 dispatch_flags;
  i32 max_render_size[2];
  i32 optical_flow_half_res_mode;
  i32 num_instances;
  i32 interpolation_rect_base[2];
  i32 interpolation_rect_size[2];
  float camera_mv[2];   // full-frame curr -> prev global camera MV in UV space
  u32 camera_enabled;   // 1 = global camera motion active, 0 = per-pixel flow only
  u32 back_buffer_transfer_function;
  float min_max_luminance[2];
  float tan_half_fov;
  u32 frame_index_since_last_reset;
  float jitter[2];
  float motion_vector_scale[2];
  u32 output_srgb_encode;
  u32 depth_enabled;
  u32 depth_inverted;
  u32 hud_enabled;
};
static_assert(sizeof(trt_tfx_fg_cb_fi) == 192, "cbFI must be 192 bytes");
static_assert(offsetof(trt_tfx_fg_cb_fi, camera_mv) == 128, "cbFI camera_mv offset");
static_assert(offsetof(trt_tfx_fg_cb_fi, camera_enabled) == 136, "cbFI camera_enabled offset");

struct trt_tfx_fg_cb_fi_hud {
  u32 hud_enabled;
  u32 hud_nearest;      // 0 = curr_real, 1 = prev_real
  u32 hud_rect_count;   // 0..8
  u32 hud_use_mask_tex; // 0 = rects only, 1 = also sample r_hud_mask (t10)
  i32 hud_rects[8][4];  // {x, y, w, h}
};
static_assert(sizeof(trt_tfx_fg_cb_fi_hud) == 144, "cbFI_HUD must be 144 bytes");

struct trt_tfx_fg_cb_fi_spd {
  u32 mips;
  u32 num_work_groups;
  u32 wg_offset_x;
  u32 wg_offset_y;
};
static_assert(sizeof(trt_tfx_fg_cb_fi_spd) == 16, "cbInpaintingPyramid must be 16 bytes");

static inline trt_tfx_fg_cb_fi trt_tfx_fg_fill_cb_fi(
    u32 w, u32 h, u32 frame_index_since_reset, bool reset,
    u32 transfer_function, bool output_srgb_encode,
    bool depth_enabled = false, bool depth_inverted = false,
    bool hud_enabled = false, bool camera_enabled = false,
    float camera_mv_uv_x = 0.0f, float camera_mv_uv_y = 0.0f) {
  trt_tfx_fg_cb_fi cb{};
  const i32 iw = static_cast<i32>(w);
  const i32 ih = static_cast<i32>(h);
  cb.render_size[0] = iw;
  cb.render_size[1] = ih;
  cb.display_size[0] = iw;
  cb.display_size[1] = ih;
  cb.display_size_rcp[0] = w ? (1.0f / static_cast<float>(w)) : 0.0f;
  cb.display_size_rcp[1] = h ? (1.0f / static_cast<float>(h)) : 0.0f;
  cb.camera_near = 0.1f;
  cb.camera_far = 1000.0f;
  cb.upscaler_target_size[0] = iw;
  cb.upscaler_target_size[1] = ih;
  cb.mode = 0;
  cb.reset = reset ? 1 : 0;
  cb.delta_time = 1.0f / 30.0f;
  cb.optical_flow_scale[0] = cb.display_size_rcp[0];
  cb.optical_flow_scale[1] = cb.display_size_rcp[1];
  cb.optical_flow_block_size = 8;
  cb.max_render_size[0] = iw;
  cb.max_render_size[1] = ih;
  cb.num_instances = 1;
  cb.interpolation_rect_base[0] = 0;
  cb.interpolation_rect_base[1] = 0;
  cb.interpolation_rect_size[0] = iw;
  cb.interpolation_rect_size[1] = ih;
  cb.back_buffer_transfer_function = transfer_function;
  cb.min_max_luminance[0] = 0.0f;
  cb.min_max_luminance[1] = 1.0f;
  cb.tan_half_fov = 0.5f;
  cb.frame_index_since_last_reset = frame_index_since_reset;
  cb.motion_vector_scale[0] = 1.0f;
  cb.motion_vector_scale[1] = 1.0f;
  cb.output_srgb_encode = output_srgb_encode ? 1u : 0u;
  cb.depth_enabled = depth_enabled ? 1u : 0u;
  cb.depth_inverted = depth_inverted ? 1u : 0u;
  cb.hud_enabled = hud_enabled ? 1u : 0u;
  cb.camera_mv[0] = camera_enabled ? camera_mv_uv_x : 0.0f;
  cb.camera_mv[1] = camera_enabled ? camera_mv_uv_y : 0.0f;
  cb.camera_enabled = camera_enabled ? 1u : 0u;
  return cb;
}

struct trt_tfx_camera_rect {
  i32 x, y, width, height;
};

struct trt_tfx_camera_estimate {
  bool reliable = false;
  float mv_px_x = 0.0f;
  float mv_px_y = 0.0f;
  float mv_uv_x = 0.0f;
  float mv_uv_y = 0.0f;
  float inlier_ratio = 0.0f;
  float nonzero_inlier_ratio = 0.0f;
  u32 total_blocks = 0;
  u32 nonzero_blocks = 0;
  u32 inlier_blocks = 0;
  const char* reason = "uninitialized";
};

// Estimate dominant global camera motion (curr -> prev, pixels and normalized UV)
// from level-0 packed int16x2 optical-flow blocks (of_w x of_h). Returns
// reliable=false with an explicit reason whenever no clear translational
// consensus exists so the generator falls back honestly to per-pixel flow.
static inline trt_tfx_camera_estimate trt_tfx_estimate_camera_motion(
    const u32* of_packed, u32 of_w, u32 of_h, u32 img_w, u32 img_h,
    u32 row_pitch_bytes = 0u, const trt_tfx_camera_rect* hud_rects = nullptr,
    u32 hud_rect_count = 0u, bool scene_changed = false) {
  trt_tfx_camera_estimate out{};
  if (scene_changed) {
    out.reason = "scene-change";
    return out;
  }
  if (!of_packed || of_w == 0u || of_h == 0u || img_w == 0u || img_h == 0u) {
    out.reason = "insufficient-blocks";
    return out;
  }
  const u32 min_pitch = of_w * 4u;
  const u32 pitch = (row_pitch_bytes >= min_pitch) ? row_pitch_bytes : min_pitch;
  const i32 max_dx = static_cast<i32>(img_w / 2u);
  const i32 max_dy = static_cast<i32>(img_h / 2u);

  std::vector<u32> nonzero;
  nonzero.reserve(static_cast<size_t>(of_w) * static_cast<size_t>(of_h));
  const u8* base = reinterpret_cast<const u8*>(of_packed);
  for (u32 by = 0u; by < of_h; ++by) {
    const u32* row = reinterpret_cast<const u32*>(base + static_cast<size_t>(by) * pitch);
    const i32 py = static_cast<i32>(by * 8u + 4u);
    for (u32 bx = 0u; bx < of_w; ++bx) {
      if (hud_rects && hud_rect_count > 0u) {
        const i32 px = static_cast<i32>(bx * 8u + 4u);
        bool in_hud = false;
        for (u32 r = 0u; r < hud_rect_count; ++r) {
          const auto& hr = hud_rects[r];
          if (px >= hr.x && py >= hr.y &&
              px < hr.x + hr.width && py < hr.y + hr.height) {
            in_hud = true;
            break;
          }
        }
        if (in_hud) continue;
      }
      ++out.total_blocks;
      const u32 p = row[bx];
      const i32 vx = static_cast<i16>(static_cast<u16>(p & 0xFFFFu));
      const i32 vy = static_cast<i16>(static_cast<u16>((p >> 16) & 0xFFFFu));
      if (vx == 0 && vy == 0) continue;
      if (vx < -max_dx || vx > max_dx || vy < -max_dy || vy > max_dy) continue;
      ++out.nonzero_blocks;
      nonzero.push_back((static_cast<u32>(static_cast<u16>(static_cast<i16>(vx))) << 16) |
                        static_cast<u32>(static_cast<u16>(static_cast<i16>(vy))));
    }
  }

  if (out.total_blocks < 8u) {
    out.reason = "insufficient-blocks";
    return out;
  }
  if (out.nonzero_blocks == 0u || out.nonzero_blocks * 100u < out.total_blocks * 20u) {
    out.reason = "static";
    return out;
  }

  std::sort(nonzero.begin(), nonzero.end());
  struct mv_bin {
    i32 x;
    i32 y;
    u32 count;
  };
  std::vector<mv_bin> bins;
  bins.reserve(64u);
  for (size_t i = 0; i < nonzero.size();) {
    const u32 key = nonzero[i];
    size_t j = i + 1u;
    while (j < nonzero.size() && nonzero[j] == key) ++j;
    const i32 bx = static_cast<i16>(static_cast<u16>((key >> 16) & 0xFFFFu));
    const i32 by = static_cast<i16>(static_cast<u16>(key & 0xFFFFu));
    bins.push_back({bx, by, static_cast<u32>(j - i)});
    i = j;
  }
  std::sort(bins.begin(), bins.end(), [](const mv_bin& a, const mv_bin& b) {
    return a.count > b.count;
  });

  const size_t cand_limit = bins.size() < 32u ? bins.size() : 32u;
  u32 best_inliers = 0u;
  i64 best_sum_x = 0;
  i64 best_sum_y = 0;
  for (size_t c = 0; c < cand_limit; ++c) {
    const i32 cx = bins[c].x;
    const i32 cy = bins[c].y;
    u32 inliers = 0u;
    i64 sx = 0;
    i64 sy = 0;
    for (const auto& b : bins) {
      if (b.x >= cx - 1 && b.x <= cx + 1 && b.y >= cy - 1 && b.y <= cy + 1) {
        inliers += b.count;
        sx += static_cast<i64>(b.x) * static_cast<i64>(b.count);
        sy += static_cast<i64>(b.y) * static_cast<i64>(b.count);
      }
    }
    if (inliers > best_inliers) {
      best_inliers = inliers;
      best_sum_x = sx;
      best_sum_y = sy;
    }
  }

  out.inlier_blocks = best_inliers;
  out.inlier_ratio = static_cast<float>(best_inliers) / static_cast<float>(out.total_blocks);
  out.nonzero_inlier_ratio =
      static_cast<float>(best_inliers) / static_cast<float>(out.nonzero_blocks);

  if (best_inliers == 0u ||
      best_inliers * 100u < out.total_blocks * 20u ||
      best_inliers * 100u < out.nonzero_blocks * 55u) {
    out.reason = "no-consensus";
    return out;
  }

  const float mean_x = static_cast<float>(best_sum_x) / static_cast<float>(best_inliers);
  const float mean_y = static_cast<float>(best_sum_y) / static_cast<float>(best_inliers);
  if (std::sqrt(mean_x * mean_x + mean_y * mean_y) < 0.75f) {
    out.reason = "sub-threshold";
    return out;
  }

  out.reliable = true;
  out.mv_px_x = mean_x;
  out.mv_px_y = mean_y;
  out.mv_uv_x = mean_x / static_cast<float>(img_w);
  out.mv_uv_y = mean_y / static_cast<float>(img_h);
  out.reason = "ok";
  return out;
}

// Compute exact byte budget for TFX buffers (4 Bpp UNORM/sRGB, 8 Bpp FP16).
// When frame_gen_enabled is true, adds all Phase 1 internal-res FSR 3.1 optical-flow
// and frame-interpolation allocations to fg_* and total_bytes.
static inline trt_tfx_memory_budget trt_tfx_estimate_memory(
    int pass, u32 src_w, u32 src_h, u32 dst_w, u32 dst_h,
    u32 bytes_per_pixel, bool guest_has_srv, u32 sample_count,
    bool frame_gen_enabled = false, bool depth_enabled = false,
    bool hud_enabled = false) {
  trt_tfx_memory_budget m{};
  if (pass == TRT_TFX_PASS_NONE || !bytes_per_pixel) return m;
  const u64 bpp = static_cast<u64>(bytes_per_pixel);
  const u64 samples = sample_count > 1u ? static_cast<u64>(sample_count) : 1ull;
  if (src_w != dst_w || src_h != dst_h) {
    m.guest_backbuffer_bytes = static_cast<u64>(src_w) * src_h * bpp * samples;
    if (samples > 1ull) {
      m.guest_resolve_bytes = static_cast<u64>(src_w) * src_h * bpp;
    }
  }
  if (pass == TRT_TFX_PASS_EASU_RCAS) {
    m.easu_intermediate_bytes = static_cast<u64>(dst_w) * dst_h * bpp;
  }
  if (!guest_has_srv) {
    m.rcas_src_copy_bytes = static_cast<u64>(src_w) * src_h * bpp;
  }
  m.cbuffer_bytes = 80u;  // 5 x uint4 (80 bytes, 16-byte aligned for D3D11)
  if (frame_gen_enabled && src_w > 0u && src_h > 0u) {
    m.fg_history_frames_bytes = 3ull * src_w * src_h * bpp;  // prev_real + fi_raw + gen
    const u32 levels = trt_tfx_fg_pyramid_levels(src_w, src_h);
    u64 luma_bytes = 0u;
    for (u32 l = 0; l < levels; ++l) {
      const u64 lw = (src_w >> l) > 1u ? (src_w >> l) : 1ull;
      const u64 lh = (src_h >> l) > 1u ? (src_h >> l) : 1ull;
      luma_bytes += lw * lh;  // R8_UINT (1 Bpp)
    }
    m.fg_luma_pyramid_bytes = 2ull * luma_bytes;

    const u32 of_w = (src_w + 7u) / 8u;
    const u32 of_h = (src_h + 7u) / 8u;
    u64 of_bytes = 0u;
    for (u32 l = 0; l < levels; ++l) {
      const u64 ow = (of_w >> l) > 1u ? (of_w >> l) : 1ull;
      const u64 oh = (of_h >> l) > 1u ? (of_h >> l) : 1ull;
      of_bytes += ow * oh * 4ull;  // R32_UINT packed int16x2
    }
    // SCD buffers: scd_histogram (2304 x R32_UINT) + scd_prev (2304 x R32_FLOAT) +
    // scd_temp (3 x R32_UINT) + scd_output (3 x R32_UINT).
    const u64 scd_bytes = (2304ull * 4ull) * 2ull + (3ull * 4ull) * 2ull;
    m.fg_optical_flow_bytes = 2ull * of_bytes + scd_bytes;

    // MV vector fields X/Y (2 x R32_UINT at OF grid) + 6-mip RGBA16F inpainting pyr (half res).
    const u64 mv_field_bytes = 2ull * of_w * of_h * 4ull;
    u64 inpaint_pyr_bytes = 0u;
    u32 pw = src_w / 2u ? src_w / 2u : 1u;
    u32 ph = src_h / 2u ? src_h / 2u : 1u;
    for (u32 mip = 0; mip < 6u; ++mip) {
      inpaint_pyr_bytes += static_cast<u64>(pw) * ph * 8ull;
      pw = pw > 1u ? (pw / 2u) : 1u;
      ph = ph > 1u ? (ph / 2u) : 1u;
    }
    m.fg_vector_field_bytes = mv_field_bytes + inpaint_pyr_bytes;
    m.fg_cbuffer_bytes = 272u;  // 32 + 32 + 192 + 16
    if (depth_enabled) {
      m.fg_depth_bytes = 2ull * src_w * src_h * 4ull;  // prev_depth + curr_depth copy
    }
    if (hud_enabled) {
      m.fg_hud_bytes = static_cast<u64>(src_w) * src_h + sizeof(trt_tfx_fg_cb_fi_hud);
    }
    m.fg_total_bytes = m.fg_history_frames_bytes + m.fg_luma_pyramid_bytes +
                       m.fg_optical_flow_bytes + m.fg_vector_field_bytes +
                       m.fg_cbuffer_bytes + m.fg_depth_bytes + m.fg_hud_bytes;
  }
  m.total_bytes = m.guest_backbuffer_bytes + m.guest_resolve_bytes +
                  m.easu_intermediate_bytes + m.rcas_src_copy_bytes +
                  m.cbuffer_bytes + m.fg_total_bytes;
  return m;
}

#endif // TIRAMISU_TFX_POLICY_H
