// tiramisu/src/trt/fsr1/tfx_fsr1.hlsl
// TFX (Tiramisu Flux) Phase 0 spatial upscaling and sharpening passes.
//
// Powered by AMD FidelityFX Super Resolution 1 (EASU + RCAS)
// Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
// Licensed under the MIT License (see ffx_a.h, ffx_fsr1.h, and THIRD-PARTY.md).

cbuffer TfxConstants : register(b0) {
  uint4 Const0;
  uint4 Const1;
  uint4 Const2;
  uint4 Const3;
  // x: color mode (0 = perceptual UNORM, 1 = sRGB SRV -> perceptual, 2 = FP16 HDR)
  // y: src_width - 1, z: src_height - 1, w: integer scale factor (>= 1)
  uint4 Params;
};

Texture2D InputTexture : register(t0);
SamplerState samLinearClamp : register(s0);

struct VSOut {
  float4 p : SV_POSITION;
  float2 uv : UV;
};

float4 TfxToPerceptual4(float4 c) {
  return pow(max(c, 0.0), 1.0 / 2.2);
}

float3 TfxToPerceptual3(float3 c) {
  return pow(max(c, 0.0), 1.0 / 2.2);
}

#if defined(TFX_PASS_EASU)

#define A_GPU 1
#define A_HLSL 1
#include "ffx_a.h"

#define FSR_EASU_F 1
AF4 FsrEasuRF(AF2 p) {
  AF4 res = InputTexture.GatherRed(samLinearClamp, p, int2(0, 0));
  return (Params.x == 1u) ? TfxToPerceptual4(res) : res;
}
AF4 FsrEasuGF(AF2 p) {
  AF4 res = InputTexture.GatherGreen(samLinearClamp, p, int2(0, 0));
  return (Params.x == 1u) ? TfxToPerceptual4(res) : res;
}
AF4 FsrEasuBF(AF2 p) {
  AF4 res = InputTexture.GatherBlue(samLinearClamp, p, int2(0, 0));
  return (Params.x == 1u) ? TfxToPerceptual4(res) : res;
}
#include "ffx_fsr1.h"

float4 main(VSOut i) : SV_TARGET {
  AF3 c;
  FsrEasuF(c, uint2(i.p.xy), Const0, Const1, Const2, Const3);
  return float4(Params.x == 2u ? max(c, 0.0) : saturate(c), 1.0);
}

#elif defined(TFX_PASS_RCAS)

#define A_GPU 1
#define A_HLSL 1
#include "ffx_a.h"

#define FSR_RCAS_F 1
#define FSR_RCAS_DENOISE 1
AF4 FsrRcasLoadF(ASU2 p) {
  int2 clamped = clamp(p, int2(0, 0), int2(Params.yz));
  return InputTexture.Load(int3(clamped, 0));
}
void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {
  if (Params.x == 1u) {
    AF3 p = TfxToPerceptual3(AF3(r, g, b));
    r = p.x;
    g = p.y;
    b = p.z;
  }
}
#include "ffx_fsr1.h"

float4 main(VSOut i) : SV_TARGET {
  AF3 c;
  FsrRcasF(c.r, c.g, c.b, uint2(i.p.xy), Const0);
  return float4(Params.x == 2u ? max(c, 0.0) : saturate(c), 1.0);
}

#elif defined(TFX_PASS_INTEGER)

float4 main(VSOut i) : SV_TARGET {
  uint2 outPos = uint2(i.p.xy);
  uint2 localPos = (outPos >= Const0.xy) ? (outPos - Const0.xy) : uint2(0u, 0u);
  uint scale = max(Params.w, 1u);
  uint2 texel = min(localPos / scale, Params.yz);
  float3 c = InputTexture.Load(int3(int2(texel), 0)).rgb;
  if (Params.x == 1u) c = TfxToPerceptual3(c);
  return float4(Params.x == 2u ? max(c, 0.0) : saturate(c), 1.0);
}

#else
#error "Define one of TFX_PASS_EASU, TFX_PASS_RCAS, or TFX_PASS_INTEGER"
#endif
