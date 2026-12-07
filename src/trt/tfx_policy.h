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

#include <cmath>
#include <cstdint>
#include <cstring>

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

struct trt_tfx_config {
  bool enabled = false;
  int mode = TRT_TFX_MODE_AUTO;
  u32 internal_width = 1280;
  u32 internal_height = 720;
  int sharpness = 80;  // 0..100 (80 -> 0.20 stops AMD default attenuation)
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

// Compute exact byte budget for TFX buffers (4 Bpp UNORM/sRGB, 8 Bpp FP16).
static inline trt_tfx_memory_budget trt_tfx_estimate_memory(
    int pass, u32 src_w, u32 src_h, u32 dst_w, u32 dst_h,
    u32 bytes_per_pixel, bool guest_has_srv, u32 sample_count) {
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
  m.total_bytes = m.guest_backbuffer_bytes + m.guest_resolve_bytes +
                  m.easu_intermediate_bytes + m.rcas_src_copy_bytes +
                  m.cbuffer_bytes;
  return m;
}

#endif // TIRAMISU_TFX_POLICY_H
