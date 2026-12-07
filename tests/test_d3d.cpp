// tiramisu/tests/test_d3d.cpp
// The graphics bridge, proven offline.
//
// The host's D3D11 device/context/swapchain are fakes here (there is no GPU
// on the Linux test box), but they are REAL COM-shaped objects: the guest
// calls them through the standard vtable slots, so the test proves the
// wiring the console needs:
//
//   D3D11CreateDevice  -> the HOST's device and context
//   CreateDXGIFactory1 -> a factory that enumerates adapters and hands out
//                         the HOST's swapchain instead of failing on the
//                         guest's fake HWND
//   ... then the guest renders and presents into that swapchain
//
// The vtable slots below are the SDK's (extracted from d3d11.h/dxgi1_2.h):
// IUnknown is 3 slots, then the interface's own methods in declaration order.
#include "../src/trt/trt.h"
#include "../src/trt/input.h"
#include "../src/trt/bridge_user32.h"
#include "../src/trt/bridge_d3d.h"
#include "../src/trt/tfx_policy.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

extern "C" {
int TRT_STDCALL trt_GetClientRect(void* hwnd, void* rect);
int trt_bridge_register_kernel32(void);
int trt_bridge_register_user32(void);
void* TRT_STDCALL trt_CreateWindowExW(u32, const wchar_t*, const wchar_t*, u32,
                                      int, int, int, int, void*, void*, void*, void*);
int TRT_STDCALL trt_SetWindowPos(void*, void*, i32, i32, i32, i32, u32);
int TRT_GUEST_ABI trt_D3D11CreateDevice(void* adapter, u32 driver_type, void* software,
                                        u32 flags, const void* feature_levels,
                                        u32 feature_level_count, u32 sdk_version,
                                        void** out_device, u32* out_level, void** out_context);
int TRT_GUEST_ABI trt_D3D11CreateDeviceAndSwapChain(void* adapter, u32 driver_type,
                                        void* software, u32 flags,
                                        const void* feature_levels,
                                        u32 feature_level_count, u32 sdk_version,
                                        void* swapchain_desc, void** out_swapchain,
                                        void** out_device, u32* out_level,
                                        void** out_context);
int TRT_GUEST_ABI trt_CreateDXGIFactory2(u32 flags, void* riid, void** out_factory);
int TRT_GUEST_ABI trt_DXGIGetDebugInterface1(u32 flags, void* riid, void** out_debug);
int TRT_GUEST_ABI trt_D3D11On12CreateDevice(
    void* device, u32 flags, const void* levels, u32 level_count,
    void* const* queues, u32 num_queues, u32 node_mask,
    void** out_device, void** out_ctx, u32* out_level);
}

// ---------------- mmap backend ----------------
namespace {

struct extent { void* base; size_t len; };
extent g_extents[16];
int g_extent_count = 0;

// named log-line capture (the feature-level contract is diagnosed by log)
char g_log_capture[64][256];
int g_log_capture_used = 0;
int log_contains(const char* needle) {
  for (int i = 0; i < g_log_capture_used; ++i)
    if (strstr(g_log_capture[i], needle)) return 1;
  return 0;
}

void* linux_alloc(size_t bytes, u64 preferred_base) {
  void* p = nullptr;
  if (preferred_base) {
    // ASan's shadow gap swallows the guest's usual preferred bases
    // (0x140000000 is INSIDE it — measured "unknown-crash" false positives):
    // under sanitizers, let the kernel pick and let the loader relocate.
#if defined(__SANITIZE_ADDRESS__) || (defined(__has_feature) && \
    (defined(__clang__) && __has_feature(address_sanitizer)))
    const uintptr_t gap_lo = 0x00008fff7000ull, gap_hi = 0x02008fff6fffull;
    if (preferred_base >= gap_lo && preferred_base <= gap_hi) preferred_base = 0;
#endif
    if (preferred_base)
      p = mmap((void*)(uintptr_t)preferred_base, bytes, PROT_READ | PROT_WRITE,
               MAP_FIXED_NOREPLACE | MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  }
  if (!p || p == MAP_FAILED)
    p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return nullptr;
  if (g_extent_count < 16) {
    g_extents[g_extent_count].base = p;
    g_extents[g_extent_count].len = bytes;
    ++g_extent_count;
  }
  return p;
}
int linux_protect(void* base, size_t bytes, unsigned prot) {
  int p = 0;
  if (prot & TRT_PROT_R) p |= PROT_READ;
  if (prot & TRT_PROT_W) p |= PROT_WRITE;
  if (prot & TRT_PROT_X) p |= PROT_EXEC;
  const size_t page = (size_t)sysconf(_SC_PAGESIZE);
  const uintptr_t b = (uintptr_t)base & ~(uintptr_t)(page - 1);
  const size_t len = ((uintptr_t)base + bytes - b + page - 1) & ~(uintptr_t)(page - 1);
  return mprotect((void*)b, len, p);
}
void linux_release(void* base, size_t bytes) {
  for (int i = 0; i < g_extent_count; ++i)
    if (g_extents[i].base == base) {
      munmap(base, g_extents[i].len);
      g_extents[i].base = nullptr;
      return;
    }
  (void)bytes;
}
void linux_log(const char* line) {
  // capture for contract assertions (feature-level negotiation logs)
  if (g_log_capture_used < (int)(sizeof(g_log_capture) / sizeof(g_log_capture[0]))) {
    snprintf(g_log_capture[g_log_capture_used++], sizeof(g_log_capture[0]),
             "%s", line);
  }
  printf("  [trt] %s\n", line);
}

// ---------------- the fake host GPU ----------------
// Every fake object is { vtable pointer } - the COM layout the guest expects.
struct com_object { const void** vtbl; };

// what the guest actually reached
int g_created_rtv = 0;
int g_cleared = 0;
int g_drew = 0;
int g_presented = 0;
int g_enumerated_adapter = 0;

// fake object identities (the guest must land on THESE)
com_object g_device_obj = {nullptr};
com_object g_context_obj = {nullptr};
com_object g_swapchain_obj = {nullptr};
com_object g_real_factory_obj = {nullptr};
com_object g_adapter_obj = {nullptr};
com_object g_texture_obj = {nullptr};
com_object g_rtv_obj = {nullptr};

extern "C" void* g_fake_context;
extern "C" void* g_fake_device;
extern "C" void* g_fake_swapchain;
extern "C" void* g_fake_texture;
extern "C" void* g_fake_rtv;
extern "C" void* g_fake_adapter;

// generic stub: every SDK slot returns S_OK; the interesting ones are below
extern "C" TRT_GUEST_ABI int fake_generic_hr(void*, void*, void*, void*) { return 0; }

static u32 g_requested_width, g_requested_height;
static u32 g_requested_swapchain_format;
static u32 g_requested_swapchain_buffers;
static u32 g_requested_sample_count, g_requested_sample_quality;
static u32 g_requested_swap_effect;
static unsigned g_prepare_presents;
static int TRT_GUEST_ABI get_alternate_backbuffer(u32 index, const void*, void** out) {
  if (!out || index != 0) return (int)0x887a0001u;
  *out = g_fake_rtv;
  return 0;
}
static void TRT_GUEST_ABI prepare_present() {
  ++g_prepare_presents;
}
static unsigned g_tfx_upscale_calls = 0;
static int g_tfx_upscale_result = 0;
static trt_tfx_present_desc g_last_tfx_desc{};
static int TRT_GUEST_ABI mock_upscale_present(const trt_tfx_present_desc* desc) {
  ++g_tfx_upscale_calls;
  if (desc) g_last_tfx_desc = *desc;
  return g_tfx_upscale_result;
}
static int g_swapchain_format_result;
static int TRT_GUEST_ABI set_swapchain_format(u32 width, u32 height, u32 format,
                                              u32 buffer_count, u32 swap_effect,
                                           u32 sample_count, u32 sample_quality) {
  g_requested_width = width;
  g_requested_height = height;
  g_requested_swapchain_format = format;
  g_requested_sample_count = sample_count;
  g_requested_sample_quality = sample_quality;
  g_requested_swapchain_buffers = buffer_count;
  g_requested_swap_effect = swap_effect;
  return g_swapchain_format_result;
}

static unsigned g_added_refs;
extern "C" TRT_GUEST_ABI u32 fake_AddRef(void*) {
  return ++g_added_refs;
}

// --- device ---
extern "C" TRT_GUEST_ABI int fake_dev_CreateRenderTargetView(void* self, void* back,
                                               void* desc, void** out) {
  (void)self; (void)back; (void)desc;
  ++g_created_rtv;
  if (out) *out = g_fake_rtv;
  return 0;
}
extern "C" TRT_GUEST_ABI int fake_dev_GetImmediateContext(void* self, void** out) {
  (void)self;
  if (out) *out = g_fake_context;
  return 0;
}

// ID3D11Device: 3 (IUnknown) + 40 own methods = 43 slots
const void* g_dev_vtbl[43] = {
    [0] = (const void*)&fake_generic_hr,   // QueryInterface
    [1] = (const void*)&fake_AddRef,   // AddRef
    [2] = (const void*)&fake_generic_hr,   // Release
    [3] = (const void*)&fake_generic_hr,   // CreateBuffer
    [4] = (const void*)&fake_generic_hr,   // CreateTexture1D
    [5] = (const void*)&fake_generic_hr,   // CreateTexture2D
    [6] = (const void*)&fake_generic_hr,   // CreateTexture3D
    [7] = (const void*)&fake_generic_hr,   // CreateShaderResourceView
    [8] = (const void*)&fake_generic_hr,   // CreateUnorderedAccessView
    [9] = (const void*)&fake_dev_CreateRenderTargetView,
    [10] = (const void*)&fake_generic_hr,  // CreateDepthStencilView
    [11] = (const void*)&fake_generic_hr,  // CreateInputLayout
    [12] = (const void*)&fake_generic_hr,  // CreateVertexShader
    [13] = (const void*)&fake_generic_hr,  // CreateGeometryShader
    [14] = (const void*)&fake_generic_hr,  // CreateGeometryShaderWithStreamOutput
    [15] = (const void*)&fake_generic_hr,  // CreatePixelShader
    [16] = (const void*)&fake_generic_hr,  // CreateHullShader
    [17] = (const void*)&fake_generic_hr,  // CreateDomainShader
    [18] = (const void*)&fake_generic_hr,  // CreateComputeShader
    [19] = (const void*)&fake_generic_hr,  // CreateClassLinkage
    [20] = (const void*)&fake_generic_hr,  // CreateBlendState
    [21] = (const void*)&fake_generic_hr,  // CreateDepthStencilState
    [22] = (const void*)&fake_generic_hr,  // CreateRasterizerState
    [23] = (const void*)&fake_generic_hr,  // CreateSamplerState
    [24] = (const void*)&fake_generic_hr,  // CreateQuery
    [25] = (const void*)&fake_generic_hr,  // CreatePredicate
    [26] = (const void*)&fake_generic_hr,  // CreateCounter
    [27] = (const void*)&fake_generic_hr,  // CreateDeferredContext
    [28] = (const void*)&fake_generic_hr,  // OpenSharedResource
    [29] = (const void*)&fake_generic_hr,  // CheckFormatSupport
    [30] = (const void*)&fake_generic_hr,  // CheckMultisampleQualityLevels
    [31] = (const void*)&fake_generic_hr,  // CheckCounterInfo
    [32] = (const void*)&fake_generic_hr,  // CheckCounter
    [33] = (const void*)&fake_generic_hr,  // CheckFeatureSupport
    [34] = (const void*)&fake_generic_hr,  // GetPrivateData
    [35] = (const void*)&fake_generic_hr,  // SetPrivateData
    [36] = (const void*)&fake_generic_hr,  // SetPrivateDataInterface
    [37] = (const void*)&fake_generic_hr,  // GetFeatureLevel
    [38] = (const void*)&fake_generic_hr,  // GetCreationFlags
    [39] = (const void*)&fake_generic_hr,  // GetDeviceRemovedReason
    [40] = (const void*)&fake_dev_GetImmediateContext,
    [41] = (const void*)&fake_generic_hr,  // SetExceptionMode
    [42] = (const void*)&fake_generic_hr,  // GetExceptionMode
};

// --- device context ---
extern "C" TRT_GUEST_ABI void fake_ctx_ClearRenderTargetView(void*, void*, const float*) {
  ++g_cleared;
}
extern "C" TRT_GUEST_ABI void fake_ctx_Draw(void*, u32, u32) { ++g_drew; }
extern "C" TRT_GUEST_ABI void fake_ctx_OMSetRenderTargets(void*, u32, void**, void**) {}
extern "C" TRT_GUEST_ABI void fake_ctx_VSSetShader(void*, void*, void**, u32) {}
extern "C" TRT_GUEST_ABI void fake_ctx_PSSetShader(void*, void*, void**, u32) {}
extern "C" TRT_GUEST_ABI void fake_ctx_IASetPrimitiveTopology(void*, u32) {}

// ID3D11DeviceContext: 3 + 112 = 115 slots
const void* g_ctx_vtbl[115] = {
    [0] = (const void*)&fake_generic_hr,
    [1] = (const void*)&fake_AddRef,
    [2] = (const void*)&fake_generic_hr,
    [9] = (const void*)&fake_ctx_PSSetShader,           // PSSetShader
    [11] = (const void*)&fake_ctx_VSSetShader,          // VSSetShader
    [13] = (const void*)&fake_ctx_Draw,                 // Draw
    [24] = (const void*)&fake_ctx_IASetPrimitiveTopology,
    [33] = (const void*)&fake_ctx_OMSetRenderTargets,   // OMSetRenderTargets
    [50] = (const void*)&fake_ctx_ClearRenderTargetView,
};

// --- swapchain ---
extern "C" TRT_GUEST_ABI int fake_sc_GetBuffer(void* self, u32 index, const void* iid,
                                  void** out) {
  (void)self; (void)index; (void)iid;
  if (out) *out = g_fake_texture;
  return 0;
}
extern "C" TRT_GUEST_ABI int fake_sc_Present(void* self, u32 sync, u32 flags) {
  (void)self; (void)sync; (void)flags;
  ++g_presented;
  return 0;
}

int g_native_resize_status = 0;
unsigned g_native_resize_calls = 0;
unsigned g_native_resize1_calls = 0;
int TRT_GUEST_ABI mock_native_resize(void*, u32, u32, u32, u32, u32) {
  ++g_native_resize_calls;
  return g_native_resize_status;
}
int TRT_GUEST_ABI mock_native_resize1(void*, u32, u32, u32, u32, u32,
                                      const u32*, void* const*) {
  ++g_native_resize1_calls;
  return g_native_resize_status;
}

const void* g_sc_vtbl[41] = {
    [0] = (const void*)&fake_generic_hr,
    [1] = (const void*)&fake_AddRef,
    [2] = (const void*)&fake_generic_hr,
    [8] = (const void*)&fake_sc_Present,   // Present
    [9] = (const void*)&fake_sc_GetBuffer, // GetBuffer
    [13] = (const void*)&mock_native_resize,
    [39] = (const void*)&mock_native_resize1,
};

// --- the console's real factory (the one the shim forwards to) ---
extern "C" TRT_GUEST_ABI int fake_real_EnumAdapters1(void* self, u32 index, void** adapter) {
  (void)self; (void)index;
  ++g_enumerated_adapter;
  if (adapter) *adapter = g_fake_adapter;
  return 0;
}
extern "C" TRT_GUEST_ABI int fake_real_EnumAdapters(void* self, u32 index, void** adapter) {
  (void)self; (void)index;
  ++g_enumerated_adapter;
  if (adapter) *adapter = g_fake_adapter;
  return 0;
}
// IDXGIFactory2: 3 + 22 = 25 slots
const void* g_real_factory_vtbl[25] = {
    [0] = (const void*)&fake_generic_hr,
    [1] = (const void*)&fake_generic_hr,
    [2] = (const void*)&fake_generic_hr,
    [7] = (const void*)&fake_real_EnumAdapters,
    [12] = (const void*)&fake_real_EnumAdapters1,
};

u8* read_file(const char* path, size_t* size) {
  FILE* f = fopen(path, "rb");
  if (!f) return nullptr;
  fseek(f, 0, SEEK_END);
  const long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  u8* buf = (u8*)malloc((size_t)n);
  const size_t got = fread(buf, 1, (size_t)n, f);
  fclose(f);
  *size = got;
  return buf;
}

u64 win64_call(void* fn, u64 a, u64 b, u64 c) {
  u64 args[3] = {a, b, c};
  u64 ret;
  asm volatile(
    "movq %[a0], %%rcx\n"
    "movq %[a1], %%rdx\n"
    "movq %[a2], %%r8\n"
    "subq $48, %%rsp\n"
    "call *%[fn]\n"
    "addq $48, %%rsp\n"
    : "=a"(ret)
    : [a0] "m"(args[0]), [a1] "m"(args[1]), [a2] "m"(args[2]),
      [fn] "r"(fn)
    : "rcx", "rdx", "r8", "r9", "r10", "r11",
      "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "memory", "cc");
  return ret;
}

int failures = 0;
#define CHECK(cond, msg)                                             \
  do {                                                               \
    if (cond) printf("  PASS %s\n", msg);                            \
    else { printf("  FAIL %s\n", msg); ++failures; }                 \
  } while (0)

} // namespace

extern "C" void* g_fake_context = (void*)&g_context_obj;
extern "C" void* g_fake_device = (void*)&g_device_obj;
extern "C" void* g_fake_swapchain = (void*)&g_swapchain_obj;
extern "C" void* g_fake_texture = (void*)&g_texture_obj;
extern "C" void* g_fake_rtv = (void*)&g_rtv_obj;
extern "C" void* g_fake_adapter = (void*)&g_adapter_obj;

int main(int argc, char** argv) {
  if (argc < 2) {
    printf("usage: test_d3d <guest.exe>\n");
    return 2;
  }
  size_t size = 0;
  u8* file = read_file(argv[1], &size);
  if (!file) { printf("cannot read %s\n", argv[1]); return 2; }

  trt_backend be{&linux_alloc, &linux_protect, &linux_release, &linux_log,
                 nullptr};
  trt_bridge_boot(&be);
  trt_bridge_register_kernel32();
  trt_bridge_register_user32();

  // publish the "host GPU" to the bridge
  trt_gpu_hooks hooks{};
  hooks.device = g_fake_device;
  hooks.context = g_fake_context;
  hooks.swapchain = g_fake_swapchain;
  hooks.factory = &g_real_factory_obj;
  hooks.feature_level = 0xb000;  // D3D_FEATURE_LEVEL_11_0 (Series-class host)
  hooks.width = 1280;
  hooks.height = 720;
  trt_gpu_set_hooks(&hooks);

  // wire the fake COM objects to their vtables
  g_device_obj.vtbl = g_dev_vtbl;
  g_context_obj.vtbl = g_ctx_vtbl;
  g_swapchain_obj.vtbl = g_sc_vtbl;
  g_real_factory_obj.vtbl = g_real_factory_vtbl;

  printf("tiramisu D3D11/DXGI bridge test\n");

  trt_resolver rs;
  trt_resolver_default(&rs);
  trt_image* img = nullptr;
  const int rc = trt_map_pe(&be, &rs, file, size, &img);
  CHECK(rc == TRT_OK, "guest PE maps (d3d11/dxgi imports bound)");
  if (rc != TRT_OK || !img) {
    printf("  map failed: %s (%s)\n", trt_errstr(rc),
           img ? img->last_detail : "no image");
    free(file);
    return 1;
  }
  CHECK(trt_seal_image(&be, img) == TRT_OK, "image sealed (W^X)");

  const u64 ret = win64_call(img->base + img->entry_rva, 0, 0, 0);
  printf("  guest returned 0x%llx (want 0xff)\n", (unsigned long long)ret);
  CHECK(ret == 0xFFull, "guest completed the whole D3D11 frame");

  CHECK(g_enumerated_adapter == 1,
        "adapter enumeration reached the console's real factory");
  CHECK(g_created_rtv == 1, "guest created a render target on the host device");
  CHECK(g_cleared == 1, "guest cleared the host's render target");
  CHECK(g_drew == 1, "guest issued a draw on the host's context");
  CHECK(g_presented == 1,
        "guest presented into the HOST's swapchain (not its own)");

  // ---- Stage 3: D3D11 feature-level contract (direct bridge calls) ----
  printf("\nfeature-level contract (Windows semantics):\n");
  g_log_capture_used = 0;
  void* dev = nullptr;
  void* ctx = nullptr;
  u32 got_level = 0;

  // {12_1, 11_1, 11_0} on an 11_0 host -> falls through to 11_0, S_OK
  const u32 req_modern[] = {0xc100, 0xb100, 0xb000};
  g_added_refs = 0;
  int hr = trt_D3D11CreateDevice(nullptr, 1, nullptr, 0, req_modern, 3, 7,
                                 &dev, &got_level, &ctx);
  CHECK(hr == 0 && got_level == 0xb000,
        "request {12_1, 11_1, 11_0} on FL 11_0 host -> S_OK, FL 0xb000");
  CHECK(g_added_refs == 2, "D3D11CreateDevice retains the returned device and context");
  CHECK(log_contains("d3d: guest requests FL 0xC100, host max 0xB000 - skipped") &&
            log_contains("d3d: guest requests FL 0xB100, host max 0xB000 - skipped"),
        "skipped levels each get the named skip log");

  // {11_1} only on an 11_0 host -> E_INVALIDARG + the named unmet log
  g_log_capture_used = 0;
  const u32 req_111[] = {0xb100};
  got_level = 0xdeadbeef;
  hr = trt_D3D11CreateDevice(nullptr, 1, nullptr, 0, req_111, 1, 7, &dev,
                             &got_level, &ctx);
  CHECK((u32)hr == 0x80070057u,
        "request {11_1} only on FL 11_0 host -> E_INVALIDARG");
  CHECK(got_level == 0xdeadbeef, "out_level untouched on contract failure");
  CHECK(log_contains("d3d: guest minimum FL 0xB100 unmet (host max 0xB000) -> "
                     "E_INVALIDARG"),
        "unmet minimum logs the modern-engine diagnosis line");

  // NULL request -> host real level, S_OK (existing behavior kept)
  got_level = 0;
  hr = trt_D3D11CreateDevice(nullptr, 1, nullptr, 0, nullptr, 0, 7, &dev,
                             &got_level, &ctx);
  CHECK(hr == 0 && got_level == 0xb000,
        "NULL request -> S_OK with the host's real level");

  // {10_1, 10_0} -> first supported is 10_1
  const u32 req_legacy[] = {0xa100, 0xa000};
  got_level = 0;
  hr = trt_D3D11CreateDevice(nullptr, 1, nullptr, 0, req_legacy, 2, 7, &dev,
                             &got_level, &ctx);
  CHECK(hr == 0 && got_level == 0xa100,
        "request {10_1, 10_0} -> S_OK with FL 0xa100 (first supported)");
  CHECK(log_contains("d3d: FL contract -> 0xA100 (requested 2 levels)"),
        "final pick logged as the contract line");

  // Readback accounting ignores texture pitch padding and alpha-only black.
  const u8 pixels[24] = {
      0, 0, 0, 255, 120, 0, 0, 0, 255, 255, 255, 255,
      0, 0, 200, 255, 12, 12, 12, 255, 255, 255, 255, 255
  };
  CHECK(trt_gpu_count_lit_rgb32(pixels, 2, 2, 12) == 2,
        "surface probe counts RGB content and excludes alpha and row padding");
  CHECK(trt_gpu_count_lit_rgb32(pixels, 4, 2, 12) == 0,
        "surface probe refuses an invalid row pitch");

  // Combined creation must deliver the same desktop compatibility proxy
  // as the factory, including the virtual backbuffer and present hooks.
  void* sc = nullptr;
  const u32 req_asc[] = {0xb100, 0xb000};
  u32 desc[18] = {};
  desc[0] = 1024;
  desc[1] = 576;
  desc[4] = 29;  // DXGI_FORMAT_R8G8B8A8_UNORM_SRGB
  desc[7] = 4;   // Multisampled desktop DISCARD backbuffer.
  desc[8] = 1;
  desc[10] = 2;
  desc[15] = 0;   // DXGI_SWAP_EFFECT_DISCARD
  hooks.configure_d3d11_swapchain = &set_swapchain_format;
  hooks.get_d3d11_backbuffer = &get_alternate_backbuffer;
  hooks.prepare_d3d11_present = &prepare_present;
  trt_gpu_set_hooks(&hooks);
  trt_gpu_reset_render_stats();
  g_added_refs = 0;
  got_level = 0;
  hr = trt_D3D11CreateDeviceAndSwapChain(nullptr, 1, nullptr, 0, req_asc, 2, 7,
                                         desc, &sc, &dev, &got_level, &ctx);
  CHECK(hr == 0 && got_level == 0xb000 && sc && sc != g_fake_swapchain,
        "combined creation returns the compatibility proxy");
  CHECK(g_requested_width == 1024 && g_requested_height == 576 &&
            g_requested_swapchain_format == 29 && g_requested_swapchain_buffers == 2 &&
            g_requested_swap_effect == 0,
        "combined creation forwards guest dimensions, format, buffer count and swap effect");
  CHECK(g_requested_sample_count == 4 && g_requested_sample_quality == 1,
        "combined creation requests a real multisampled host texture");
  CHECK(trt_gpu_d3d11_uses_stable_backbuffer(2, 0) &&
            !trt_gpu_d3d11_uses_stable_backbuffer(2, 3),
        "desktop DISCARD gets a stable backbuffer while native flip keeps rotating");
  CHECK(g_added_refs == 2, "combined creation retains the device and context");
  if (sc && sc != g_fake_swapchain) {
    const void** vt = *(const void***)sc;
    using buffer_fn = int (TRT_GUEST_ABI *)(void*, u32, const void*, void**);
    using present_fn = int (TRT_GUEST_ABI *)(void*, u32, u32);
    using get_desc_fn = int (TRT_GUEST_ABI *)(void*, void*);
    using resize_fn = int (TRT_GUEST_ABI *)(void*, u32, u32, u32, u32, u32);
    using index_fn = u32 (TRT_GUEST_ABI *)(void*);
    u32 reported[18]{};
    CHECK(((get_desc_fn)vt[12])(sc, reported) == 0 &&
              reported[0] == 1024 && reported[1] == 576 &&
              reported[4] == 29 && reported[10] == 2 && reported[15] == 0,
          "GetDesc describes the guest sRGB desktop chain");
    CHECK(reported[7] == 4 && reported[8] == 1,
          "desktop GetDesc preserves the multisample count and quality");
    u32 reported1[12] = {};
    CHECK(((get_desc_fn)vt[18])(sc, reported1) == 0 &&
              reported1[4] == 4 && reported1[5] == 1,
          "GetDesc1 preserves the same multisample description");
    CHECK(((index_fn)vt[36])(sc) == 0, "stable backbuffer stays at index zero");
    CHECK(((resize_fn)vt[13])(sc, 0, 1280, 720, 0, 0) == 0 &&
              g_requested_width == 1280 && g_requested_height == 720 &&
              g_requested_swapchain_buffers == 2 && g_requested_swap_effect == 0,
          "ResizeBuffers retains the guest count and swap effect for zero count");
    CHECK(g_requested_sample_count == 4 && g_requested_sample_quality == 1,
          "ResizeBuffers keeps the original sample configuration");
    void* buffer = nullptr;
    CHECK(((buffer_fn)vt[9])(sc, 0, nullptr, &buffer) == 0 && buffer == g_fake_rtv,
          "combined swapchain exposes the virtual guest backbuffer");
    CHECK(((present_fn)vt[8])(sc, 0, 1u) == 0 && g_prepare_presents == 0,
          "combined swapchain skips preparation for a test present");
    CHECK(((present_fn)vt[8])(sc, 0, 0) == 0 && g_prepare_presents == 1,
          "combined swapchain copies the virtual surface for a real present");
  }
  trt_gpu_render_stats stats{};
  trt_gpu_get_render_stats(&stats);
  CHECK(stats.d3d11_device_calls == 1 && stats.d3d11_swapchains == 1 &&
            stats.d3d11_get_buffer_calls == 1 && stats.d3d11_present_calls == 1 &&
            stats.d3d11_successful_presents == 1 &&
            stats.d3d11_stable_backbuffer == 1 && stats.d3d11_buffer_count == 2,
        "render counters exclude test presents and report the virtual surface");
  CHECK(stats.d3d11_width == 1280 && stats.d3d11_height == 720,
        "render counters report the last successful guest size");
  desc[15] = 3;  // DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL
  hr = trt_D3D11CreateDeviceAndSwapChain(nullptr, 1, nullptr, 0, req_asc, 2, 7,
                                         desc, &sc, &dev, &got_level, &ctx);
  CHECK(static_cast<u32>(hr) == 0x887a0001u && !sc && !dev && !ctx,
        "DXGI rejects a multisampled flip swap chain");
  desc[15] = 0;


  g_swapchain_format_result = (int)0x80070057u;
  g_added_refs = 0;
  hr = trt_D3D11CreateDeviceAndSwapChain(nullptr, 1, nullptr, 0, req_asc, 2, 7,
                                         desc, &sc, &dev, nullptr, &ctx);
  CHECK(hr == g_swapchain_format_result && !sc && !dev && !ctx && g_added_refs == 0,
        "failed combined creation clears outputs and does not retain COM objects");
  g_swapchain_format_result = 0;
  g_prepare_presents = 0;
  g_presented = 1;  // Restore the count from the guest frame above.
  hooks.configure_d3d11_swapchain = nullptr;
  hooks.get_d3d11_backbuffer = nullptr;
  hooks.prepare_d3d11_present = nullptr;
  trt_gpu_set_hooks(&hooks);

  // AndSwapChain: {9_1} -> 9_1
  const u32 req_91[] = {0x9100};
  got_level = 0;
  hr = trt_D3D11CreateDeviceAndSwapChain(nullptr, 1, nullptr, 0, req_91, 1, 7,
                                         nullptr, &sc, &dev, &got_level, &ctx);
  CHECK(hr == 0 && got_level == 0x9100,
        "AndSwapChain {9_1} -> S_OK, FL 0x9100");

  // ---- DXGI 3-arg CreateDXGIFactory2, 4-arg CreateSwapChain, UWP safety ----
  void* dxgi_fac = nullptr;
  hr = trt_CreateDXGIFactory2(0, nullptr, &dxgi_fac);
  CHECK(hr == 0 && dxgi_fac != nullptr,
        "CreateDXGIFactory2(0, riid, out) 3-arg returns wrapped factory");
  if (dxgi_fac) {
    const void** fvt = *(const void***)dxgi_fac;
    using enum_t = int (TRT_GUEST_ABI *)(void*, u32, void**);
    using csc_t = int (TRT_GUEST_ABI *)(void*, void*, void*, void**);
    using hwnd_sc_fn = int (TRT_GUEST_ABI *)(void*, void*, void*, void*, void*, void*, void**);
    void* adp = nullptr;
    const int ehr = ((enum_t)fvt[7])(dxgi_fac, 0, &adp);
    CHECK(ehr == 0 && adp == g_fake_adapter && g_enumerated_adapter == 2,
          "IDXGIFactory::EnumAdapters delegates via TRT_GUEST_ABI");

    void* proxy_sc = nullptr;
    const int schr = ((csc_t)fvt[10])(dxgi_fac, dev, nullptr, &proxy_sc);
    CHECK(schr == 0 && proxy_sc != nullptr,
          "IDXGIFactory::CreateSwapChain (4-arg) yields proxy swapchain");
    if (proxy_sc) {
      const void** svt = *(const void***)proxy_sc;
      using parent_fn = int (TRT_GUEST_ABI *)(void*, const void*, void**);
      using ref_fn = u32 (TRT_GUEST_ABI *)(void*);
      struct Guid { u32 data1; u16 data2, data3; u8 data4[8]; };
      const Guid factory_iid{0x7b7166ec, 0x21c7, 0x44ae, {0xb2,0x1a,0xc9,0xae,0x32,0x1a,0xe3,0x69}};
      const Guid adapter_iid{0x2411e7e1, 0x12ac, 0x4ccf, {0xbd,0x14,0x97,0x98,0xe8,0x53,0x4d,0xc0}};
      const Guid unknown{};
      constexpr int no_interface = static_cast<int>(0x80004002u);
      void* parent = nullptr;
      const u32 baseline = ((ref_fn)fvt[1])(dxgi_fac);
      ((ref_fn)fvt[2])(dxgi_fac);
      CHECK(((parent_fn)svt[6])(proxy_sc, &factory_iid, &parent) == 0 && parent == dxgi_fac,
            "swap chain exposes the same guest factory that created it");
      if (parent == dxgi_fac) {
        CHECK(((ref_fn)fvt[2])(parent) + 1 == baseline, "parent query owns one factory reference");
      }
      parent = proxy_sc;
      CHECK(((parent_fn)svt[6])(proxy_sc, &unknown, &parent) == no_interface && !parent,
            "swap chain clears the parent for an unsupported interface");
      parent = proxy_sc;
      CHECK(((parent_fn)fvt[6])(dxgi_fac, &factory_iid, &parent) == no_interface && !parent,
            "root DXGI factory has no parent");
      struct { u32 fields[5]; u32 guard[2]; } fullscreen{
          {9, 9, 9, 9, 9}, {0xababababu, 0xcdcdcdcdu}};
      using fullscreen_desc_t = int (TRT_GUEST_ABI *)(void*, void*);
      CHECK(((fullscreen_desc_t)svt[19])(proxy_sc, fullscreen.fields) == 0 &&
                fullscreen.fields[0] == 0 && fullscreen.fields[1] == 0 &&
                fullscreen.fields[2] == 0 && fullscreen.fields[3] == 0 &&
                fullscreen.fields[4] == 1,
            "GetFullscreenDesc writes Windowed at the Win32 ABI offset");
      CHECK(fullscreen.guard[0] == 0xababababu && fullscreen.guard[1] == 0xcdcdcdcdu,
            "GetFullscreenDesc stays within the 20-byte structure");
      using fs_t = int (TRT_GUEST_ABI *)(void*, int, void*);
      using rb_t = int (TRT_GUEST_ABI *)(void*, u32, u32, u32, u32, u32);
      using pres_t = int (TRT_GUEST_ABI *)(void*, u32, u32);
      CHECK(((fs_t)svt[10])(proxy_sc, 1, nullptr) == static_cast<int>(0x887A0022u),
            "exclusive fullscreen reports DXGI_ERROR_NOT_CURRENTLY_AVAILABLE");
      CHECK(((fs_t)svt[10])(proxy_sc, 0, nullptr) == 0 &&
                ((fs_t)svt[10])(proxy_sc, 0, adp) == static_cast<int>(0x887A0001u),
            "returning to windowed mode requires a null target");
      CHECK(((rb_t)svt[13])(proxy_sc, 2, 1920, 1080, 87, 0) == 0,
            "IDXGISwapChain::ResizeBuffers handles fixed CoreWindow cleanly");
      CHECK(((pres_t)svt[8])(proxy_sc, 0, 0x200u) == 0 && g_presented == 2,
            "IDXGISwapChain::Present strips ALLOW_TEARING and forwards");
      constexpr int invalid_resize = static_cast<int>(0x887A0001u);
      hooks.swapchain3 = g_fake_swapchain;
      trt_gpu_set_hooks(&hooks);
      g_native_resize_status = invalid_resize;
      g_native_resize_calls = g_native_resize1_calls = 0;
      CHECK(((rb_t)svt[13])(proxy_sc, 2, 1920, 1080, 87, 0) == invalid_resize,
            "a native ResizeBuffers failure reaches the guest");
      using resize1_fn = int (TRT_GUEST_ABI *)(void*, u32, u32, u32, u32, u32,
                                              const u32*, void* const*);
      CHECK(((resize1_fn)svt[39])(proxy_sc, 2, 1920, 1080, 87, 0, nullptr,
                                  nullptr) == invalid_resize &&
                g_native_resize1_calls == 1 && g_native_resize_calls == 1,
            "a failed ResizeBuffers1 is not retried via an incompatible API");
      g_native_resize_status = 0;

      trt_input_display_size(1920, 1080);
      using output_fn = int (TRT_GUEST_ABI *)(void*, void**);
      void* output = nullptr;
      CHECK(((output_fn)svt[15])(proxy_sc, &output) == 0 && output,
            "the CoreWindow fallback supplies a virtual output");
      if (output) {
        const auto* ovt = *static_cast<const void***>(output);
        parent = output;
        CHECK(((parent_fn)ovt[6])(output, &factory_iid, &parent) == no_interface && !parent,
              "output rejects a factory IID when its parent is an adapter");
        void* adapter = nullptr;
        CHECK(((parent_fn)ovt[6])(output, &adapter_iid, &adapter) == 0 && adapter,
              "output returns its adapter for the adapter IID");
        if (adapter) {
          const auto* adapter_vt = *static_cast<const void***>(adapter);
          parent = nullptr;
          CHECK(((parent_fn)adapter_vt[6])(adapter, &factory_iid, &parent) == 0 && parent == dxgi_fac,
                "output to adapter to factory preserves guest factory identity");
          if (parent == dxgi_fac) ((ref_fn)fvt[2])(parent);
          ((ref_fn)adapter_vt[2])(adapter);
        }
        using modes_fn = int (TRT_GUEST_ABI *)(void*, u32, u32, u32*, void*);
        using closest_fn = int (TRT_GUEST_ABI *)(void*, const void*, void*, void*);
        u32 modes[2][7]{};
        u32 n = 2;
        CHECK(((modes_fn)ovt[8])(output, 28, 0, &n, modes) == 0 && n == 2,
              "the virtual output enumerates its two supported modes");
        u32 request[7]{320, 240, 75, 1, 28, 0, 0};
        u32 matched[7]{};
        CHECK(((closest_fn)ovt[9])(output, request, matched, dev) == 0 &&
                  memcmp(matched, modes[1], sizeof(matched)) == 0 &&
                  matched[0] == 1280 && matched[1] == 720,
              "closest mode matches an enumerated mode and its refresh rate");
        request[0] = request[1] = 0;
        CHECK(((closest_fn)ovt[9])(output, request, matched, dev) == 0 &&
                  memcmp(matched, modes[0], sizeof(matched)) == 0,
              "automatic mode selection uses the active display");
        request[1] = 720;
        CHECK(((closest_fn)ovt[9])(output, request, matched, dev) < 0,
              "a partially specified display mode is rejected");
        using release_fn = u32 (TRT_GUEST_ABI *)(void*);
        ((release_fn)ovt[2])(output);
      }
      hooks.configure_d3d11_swapchain = &set_swapchain_format;
      trt_gpu_set_hooks(&hooks);
      const u32 rgba_srgb = 29;
      CHECK(((rb_t)svt[13])(proxy_sc, 1, 1920, 1080, rgba_srgb, 0) == 0 &&
                g_requested_swapchain_format == rgba_srgb &&
                g_requested_swapchain_buffers == 1,
            "D3D11 ResizeBuffers forwards the format and buffer count");
      hooks.get_d3d11_backbuffer = &get_alternate_backbuffer;
      hooks.prepare_d3d11_present = &prepare_present;
      trt_gpu_set_hooks(&hooks);
      using get_buffer_t = int (TRT_GUEST_ABI *)(void*, u32, const void*, void**);
      void* guest_backbuffer = nullptr;
      CHECK(((get_buffer_t)svt[9])(proxy_sc, 0, nullptr, &guest_backbuffer) == 0 &&
                guest_backbuffer == g_fake_rtv,
            "D3D11 GetBuffer uses the host-provided guest texture");
      ((pres_t)svt[8])(proxy_sc, 0, 1u);
      CHECK(g_prepare_presents == 0, "Present test skips the host copy");
      ((pres_t)svt[8])(proxy_sc, 0, 0);
      CHECK(g_prepare_presents == 1, "Present copies from the guest texture");
      g_swapchain_format_result = (int)0x80070057u;
      CHECK(((rb_t)svt[13])(proxy_sc, 2, 1920, 1080, rgba_srgb, 0) ==
                g_swapchain_format_result,
            "D3D11 ResizeBuffers preserves a host format error");
      g_swapchain_format_result = 0;
      void* window = trt_CreateWindowExW(0, nullptr, nullptr, 0, 0, 0, 800, 600,
                                           nullptr, nullptr, nullptr, nullptr);
      u32 window_desc[12]{};
      window_desc[2] = 87;
      window_desc[7] = 1;
      void* window_chain = nullptr;
      const int window_hr = ((hwnd_sc_fn)fvt[15])(dxgi_fac, hooks.device, window,
          window_desc, nullptr, nullptr, &window_chain);
      CHECK(window_hr == 0 && window_chain && g_requested_width == 800 &&
                g_requested_height == 600,
            "zero-sized HWND swap chain uses the guest window client dimensions");
      if (window_chain) {
        const auto* window_vt = *static_cast<const void***>(window_chain);
        using get_hwnd_fn = int (TRT_GUEST_ABI *)(void*, void**);
        void* reported_window = nullptr;
        CHECK(((get_hwnd_fn)window_vt[20])(window_chain, &reported_window) == 0 &&
                  reported_window == window,
              "GetHwnd returns the HWND associated with the guest swap chain");
        using resize_target_fn = int (TRT_GUEST_ABI *)(void*, const void*);
        const u32 mode[7]{640, 360, 60, 1, 87, 0, 0};
        CHECK(((resize_target_fn)window_vt[14])(window_chain, mode) == 0 &&
                  g_requested_width == 800 && g_requested_height == 600,
              "windowed ResizeTarget leaves the backbuffer alone until ResizeBuffers");
        CHECK(((resize_target_fn)window_vt[14])(window_chain, nullptr) ==
                  static_cast<int>(0x887a0001u),
              "ResizeTarget rejects a null target mode");
        CHECK(((rb_t)window_vt[13])(window_chain, 0, 0, 0, 0, 0) == 0 &&
                  g_requested_width == 640 && g_requested_height == 360,
              "zero-sized ResizeBuffers follows the resized guest window");
        trt_gpu_resize_stats resize{};
        trt_gpu_get_resize_stats(&resize);
        CHECK(resize.target_calls == 2 && resize.buffer_calls >= 1 &&
                  resize.buffer_requested_width == 0 && resize.buffer_requested_height == 0 &&
                  resize.buffer_client_width == 640 && resize.buffer_client_height == 360 &&
                  resize.buffer_result == 0,
              "resize diagnostics report the zero request and resolved window geometry");

        const u32 empty_mode[7]{};
        i32 client[4]{};
        CHECK(((resize_target_fn)window_vt[14])(window_chain, empty_mode) == 0 &&
                  trt_GetClientRect(window, client) &&
                  client[2] == 640 && client[3] == 360 &&
                  g_requested_width == 640 && g_requested_height == 360,
              "windowed ResizeTarget with 0x0 preserves client rect without collapsing to 0x0");
        CHECK(((rb_t)window_vt[13])(window_chain, 0, 0, 0, 0, 0) == 0 &&
                  g_requested_width == 640 && g_requested_height == 360,
              "zero-sized ResizeBuffers after empty ResizeTarget retains 640x360");
        const u32 partial_mode[7]{1280, 0, 60, 1, 87, 0, 0};
        CHECK(((resize_target_fn)window_vt[14])(window_chain, partial_mode) == 0 &&
                  trt_GetClientRect(window, client) &&
                  client[2] == 1280 && client[3] == 360,
              "ResizeTarget with one zero dimension preserves the other client dimension");
        trt_gpu_get_resize_stats(&resize);
        trt_window_size_trace trace{};
        CHECK(trt_user32_window_size_trace(resize.client_window, &trace) &&
                  trace.initial_width == 800 && trace.initial_height == 600 &&
                  trace.empty_transitions == 0,
              "DXGI identifies the actual HWND and its initial client dimensions");
        trt_SetWindowPos(window, nullptr, 0, 0, 0, 0, 0x0001u);
        trt_SetWindowPos(window, nullptr, 0, 0, 0, 37, 0x0016u);
        trt_SetWindowPos(window, nullptr, 0, 0, 640, 360, 0x0016u);
        trt_SetWindowPos(window, nullptr, 0, 0, 0, 0, 0x0002u);
        CHECK(trt_user32_window_size_trace(resize.client_window, &trace) &&
                  trace.empty_transitions == 2 && trace.prior_width == 1280 &&
                  trace.prior_height == 360 && trace.empty_width == 0 &&
                  trace.empty_height == 37 && trace.empty_flags == 0x0016u,
              "Only actual transitions count and later changes preserve the first one");

      }
      hooks.configure_d3d11_swapchain = nullptr;
      hooks.get_d3d11_backbuffer = nullptr;
      hooks.prepare_d3d11_present = nullptr;
      trt_gpu_set_hooks(&hooks);
    }
  }

  void* dbg_if = (void*)(uintptr_t)0xdeadbeef;
  CHECK((u32)trt_DXGIGetDebugInterface1(0, nullptr, &dbg_if) == 0x80004002u &&
            dbg_if == nullptr,
        "DXGIGetDebugInterface1 -> E_NOINTERFACE fail-visible");
  void* on12_dev = (void*)(uintptr_t)0xdeadbeef;
  CHECK((u32)trt_D3D11On12CreateDevice(nullptr, 0, nullptr, 0, nullptr, 0, 0,
                                       &on12_dev, nullptr, nullptr) == 0x80004001u &&
            on12_dev == nullptr,
        "D3D11On12CreateDevice -> E_NOTIMPL fail-visible");

  // ---- TFX (Tiramisu Flux) Phase 0 policy & bridge integration ----
  printf("\nTFX (FSR 1 spatial upscaling) policy & bridge hooks:\n");
  {
    // Default-off no-op.
    const trt_tfx_config off_cfg{};
    CHECK(!off_cfg.enabled, "tfx_policy: config defaults to disabled");
    const trt_tfx_render_size off_sz =
        trt_tfx_resolve_render_size(off_cfg, 1920, 1080, 2560, 1440);
    CHECK(off_sz.width == 1920 && off_sz.height == 1080 && !off_sz.overridden,
          "tfx_policy: disabled config leaves render size unchanged");
    const trt_tfx_pass_plan off_plan =
        trt_tfx_select_pass(off_cfg, 1280, 720, 2560, 1440);
    CHECK(off_plan.pass == TRT_TFX_PASS_NONE,
          "tfx_policy: disabled config selects PASS_NONE");

    // Mode selection: auto/fsr1 at 1:1 -> RCAS_ONLY; integer -> centered integer; upscale -> EASU_RCAS.
    trt_tfx_config auto_cfg{};
    auto_cfg.enabled = true;
    auto_cfg.mode = TRT_TFX_MODE_AUTO;
    const trt_tfx_pass_plan auto_1to1 =
        trt_tfx_select_pass(auto_cfg, 1920, 1080, 1920, 1080);
    CHECK(auto_1to1.pass == TRT_TFX_PASS_RCAS_ONLY &&
              auto_1to1.viewport_width == 1920 && auto_1to1.viewport_height == 1080,
          "tfx_policy: auto at 1:1 selects RCAS_ONLY");

    trt_tfx_config fsr1_cfg{};
    fsr1_cfg.enabled = true;
    fsr1_cfg.mode = TRT_TFX_MODE_FSR1;
    const trt_tfx_pass_plan fsr1_1to1 =
        trt_tfx_select_pass(fsr1_cfg, 1280, 720, 1280, 720);
    CHECK(fsr1_1to1.pass == TRT_TFX_PASS_RCAS_ONLY,
          "tfx_policy: fsr1 at 1:1 selects RCAS_ONLY");

    const trt_tfx_pass_plan fsr1_up =
        trt_tfx_select_pass(fsr1_cfg, 1280, 720, 2560, 1440);
    CHECK(fsr1_up.pass == TRT_TFX_PASS_EASU_RCAS &&
              fsr1_up.viewport_width == 2560 && fsr1_up.viewport_height == 1440 &&
              (fsr1_up.easu_const0[0] || fsr1_up.easu_const1[0] ||
               fsr1_up.easu_const2[0] || fsr1_up.easu_const3[0]),
          "tfx_policy: upscale selects EASU_RCAS with populated FSR 1 constants");

    trt_tfx_config int_cfg{};
    int_cfg.enabled = true;
    int_cfg.mode = TRT_TFX_MODE_INTEGER;
    const trt_tfx_pass_plan int_exact =
        trt_tfx_select_pass(int_cfg, 1280, 720, 2560, 1440);
    CHECK(int_exact.pass == TRT_TFX_PASS_INTEGER &&
              int_exact.integer_scale == 2 &&
              int_exact.viewport_x == 0 && int_exact.viewport_y == 0 &&
              int_exact.viewport_width == 2560 && int_exact.viewport_height == 1440,
          "tfx_policy: integer mode computes exact 2x scale for 1280x720 -> 2560x1440");

    const trt_tfx_pass_plan int_centered =
        trt_tfx_select_pass(int_cfg, 800, 600, 1920, 1080);
    CHECK(int_centered.pass == TRT_TFX_PASS_INTEGER &&
              int_centered.integer_scale == 1 &&
              int_centered.viewport_width == 800 && int_centered.viewport_height == 600 &&
              int_centered.viewport_x == 560 && int_centered.viewport_y == 240,
          "tfx_policy: integer mode centers non-multiple viewport");

    const trt_tfx_pass_plan int_letterbox =
        trt_tfx_select_pass(int_cfg, 1280, 720, 2560, 1600);
    CHECK(int_letterbox.pass == TRT_TFX_PASS_INTEGER &&
              int_letterbox.integer_scale == 2 &&
              int_letterbox.viewport_width == 2560 && int_letterbox.viewport_height == 1440 &&
              int_letterbox.viewport_x == 0 && int_letterbox.viewport_y == 80,
          "tfx_policy: integer mode centers 2x viewport vertically on 16:10 display");

    // Render-size resolution: 720p cap, aspect ratio preservation, 0x0 native, RCAS, below-target.
    const trt_tfx_render_size cap_720p =
        trt_tfx_resolve_render_size(fsr1_cfg, 2560, 1440, 2560, 1440);
    CHECK(cap_720p.width == 1280 && cap_720p.height == 720 && cap_720p.overridden,
          "tfx_policy: 720p cap downsizes 1440p guest request to 1280x720");

    const trt_tfx_render_size ar_wide =
        trt_tfx_resolve_render_size(fsr1_cfg, 2560, 1080, 2560, 1080);
    CHECK(ar_wide.width == 1280 && ar_wide.height == 540 && ar_wide.overridden,
          "tfx_policy: 720p cap preserves 21:9 aspect ratio (1280x540)");

    const trt_tfx_render_size ar_tall =
        trt_tfx_resolve_render_size(fsr1_cfg, 1200, 1600, 2560, 1600);
    CHECK(ar_tall.width == 540 && ar_tall.height == 720 && ar_tall.overridden,
          "tfx_policy: 720p cap preserves 3:4 aspect ratio (540x720)");

    trt_tfx_config native_cfg = fsr1_cfg;
    native_cfg.internal_width = 0;
    native_cfg.internal_height = 0;
    const trt_tfx_render_size native_sz =
        trt_tfx_resolve_render_size(native_cfg, 1920, 1080, 2560, 1440);
    CHECK(native_sz.width == 1920 && native_sz.height == 1080 && !native_sz.overridden,
          "tfx_policy: 0x0 internal size keeps guest size (native)");

    trt_tfx_config rcas_cfg = fsr1_cfg;
    rcas_cfg.mode = TRT_TFX_MODE_RCAS;
    const trt_tfx_render_size rcas_sz =
        trt_tfx_resolve_render_size(rcas_cfg, 2560, 1440, 2560, 1440);
    CHECK(rcas_sz.width == 2560 && rcas_sz.height == 1440 && !rcas_sz.overridden,
          "tfx_policy: RCAS mode leaves guest render size unchanged");

    const trt_tfx_render_size small_sz =
        trt_tfx_resolve_render_size(fsr1_cfg, 640, 360, 2560, 1440);
    CHECK(small_sz.width == 640 && small_sz.height == 360 && !small_sz.overridden,
          "tfx_policy: guest already below target internal size is preserved");

    // Sharpness mapping: 80 -> 0.2, 100 -> 0.0, 0 -> 1.0 (and clamped bounds).
    CHECK(fabsf(trt_tfx_sharpness_to_stops(80) - 0.2f) < 1e-5f,
          "tfx_policy: sharpness 80 maps to 0.2 stops");
    CHECK(fabsf(trt_tfx_sharpness_to_stops(100) - 0.0f) < 1e-5f,
          "tfx_policy: sharpness 100 maps to 0.0 stops");
    CHECK(fabsf(trt_tfx_sharpness_to_stops(0) - 1.0f) < 1e-5f,
          "tfx_policy: sharpness 0 maps to 1.0 stops");
    CHECK(fabsf(trt_tfx_sharpness_to_stops(-10) - 1.0f) < 1e-5f &&
              fabsf(trt_tfx_sharpness_to_stops(150) - 0.0f) < 1e-5f,
          "tfx_policy: sharpness clamps outside 0..100");

    // Memory estimator.
    const trt_tfx_memory_budget mem_none =
        trt_tfx_estimate_memory(TRT_TFX_PASS_NONE, 1280, 720, 2560, 1440, 4, true, 4);
    CHECK(mem_none.total_bytes == 0 && mem_none.easu_intermediate_bytes == 0 &&
              mem_none.guest_resolve_bytes == 0 && mem_none.cbuffer_bytes == 0,
          "tfx_policy: PASS_NONE estimates 0 bytes");

    const trt_tfx_memory_budget mem_easu =
        trt_tfx_estimate_memory(TRT_TFX_PASS_EASU_RCAS, 1280, 720, 2560, 1440, 4, true, 1);
    CHECK(mem_easu.guest_backbuffer_bytes == 1280ULL * 720ULL * 4ULL &&
              mem_easu.guest_resolve_bytes == 0 &&
              mem_easu.easu_intermediate_bytes == 2560ULL * 1440ULL * 4ULL &&
              mem_easu.rcas_src_copy_bytes == 0 &&
              mem_easu.cbuffer_bytes == 80ULL &&
              mem_easu.total_bytes == (1280ULL * 720ULL * 4ULL) +
                                          (2560ULL * 1440ULL * 4ULL) + 80ULL,
          "tfx_policy: EASU_RCAS memory budget sizes EASU target at display res + 80B cbuffer");

    const trt_tfx_memory_budget mem_msaa =
        trt_tfx_estimate_memory(TRT_TFX_PASS_EASU_RCAS, 1280, 720, 2560, 1440, 4, false, 4);
    CHECK(mem_msaa.guest_backbuffer_bytes == 1280ULL * 720ULL * 4ULL * 4ULL &&
              mem_msaa.guest_resolve_bytes == 1280ULL * 720ULL * 4ULL &&
              mem_msaa.rcas_src_copy_bytes == 1280ULL * 720ULL * 4ULL &&
              mem_msaa.cbuffer_bytes == 80ULL,
          "tfx_policy: MSAA resolve counted only when sample_count > 1");

    // String round-trips.
    CHECK(trt_tfx_mode_from_string("fsr1") == TRT_TFX_MODE_FSR1 &&
              trt_tfx_mode_from_string("integer") == TRT_TFX_MODE_INTEGER &&
              trt_tfx_mode_from_string("rcas") == TRT_TFX_MODE_RCAS &&
              trt_tfx_mode_from_string("auto") == TRT_TFX_MODE_AUTO &&
              strcmp(trt_tfx_mode_name(TRT_TFX_MODE_FSR1), "fsr1") == 0 &&
              strcmp(trt_tfx_pass_name(TRT_TFX_PASS_EASU_RCAS), "easu+rcas") == 0,
          "tfx_policy: mode and pass string helpers match expected names");

    // Bridge integration: D3D11 swapchain sizing + upscale_d3d11_present hook + fallback.
    trt_gpu_set_tfx_config(nullptr);
    CHECK(trt_gpu_tfx_is_enabled() == 0, "tfx bridge: disabled by default");

    trt_tfx_settings tfx_on{};
    tfx_on.enabled = 1;
    tfx_on.mode = TRT_TFX_MODE_FSR1;
    tfx_on.internal_width = 1280;
    tfx_on.internal_height = 720;
    tfx_on.sharpness = 80;
    trt_gpu_set_tfx_config(&tfx_on);
    trt_tfx_settings tfx_readback{};
    trt_gpu_get_tfx_config(&tfx_readback);
    CHECK(trt_gpu_tfx_is_enabled() == 1 && tfx_readback.enabled == 1 &&
              tfx_readback.mode == TRT_TFX_MODE_FSR1 &&
              tfx_readback.internal_width == 1280 &&
              tfx_readback.internal_height == 720 &&
              tfx_readback.sharpness == 80,
          "tfx bridge: config override sets and reads back cleanly");

    hooks.width = 2560;
    hooks.height = 1440;
    hooks.configure_d3d11_swapchain = &set_swapchain_format;
    hooks.get_d3d11_backbuffer = &get_alternate_backbuffer;
    hooks.prepare_d3d11_present = &prepare_present;
    hooks.upscale_d3d11_present = &mock_upscale_present;
    trt_gpu_set_hooks(&hooks);
    trt_gpu_reset_render_stats();
    g_prepare_presents = 0;
    g_tfx_upscale_calls = 0;
    g_tfx_upscale_result = 0;
    g_last_tfx_desc = {};

    u32 tfx_desc[18] = {};
    tfx_desc[0] = 2560;
    tfx_desc[1] = 1440;
    tfx_desc[4] = 87;  // DXGI_FORMAT_B8G8R8A8_UNORM
    tfx_desc[7] = 1;
    tfx_desc[10] = 2;
    tfx_desc[15] = 3;  // DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL
    void* tfx_sc = nullptr;
    void* tfx_dev = nullptr;
    void* tfx_ctx = nullptr;
    const u32 fl_11[] = {0xb000};
    const int tfx_hr = trt_D3D11CreateDeviceAndSwapChain(
        nullptr, 1, nullptr, 0, fl_11, 1, 7, tfx_desc, &tfx_sc, &tfx_dev,
        nullptr, &tfx_ctx);
    CHECK(tfx_hr == 0 && tfx_sc && g_requested_width == 1280 && g_requested_height == 720,
          "tfx bridge: swapchain configures internal 1280x720 backbuffer for 1440p request");
    if (tfx_sc) {
      const void** tvt = *static_cast<const void***>(tfx_sc);
      using pres_t = int (TRT_GUEST_ABI *)(void*, u32, u32);
      using rb_t = int (TRT_GUEST_ABI *)(void*, u32, u32, u32, u32, u32);
      CHECK(((pres_t)tvt[8])(tfx_sc, 0, 0) == 0 &&
                g_tfx_upscale_calls == 1 && g_prepare_presents == 0 &&
                g_last_tfx_desc.mode == TRT_TFX_PASS_EASU_RCAS &&
                g_last_tfx_desc.src_width == 1280 && g_last_tfx_desc.src_height == 720 &&
                g_last_tfx_desc.dst_width == 2560 && g_last_tfx_desc.dst_height == 1440 &&
                g_last_tfx_desc.sharpness == 80,
            "tfx bridge: Present routes through upscale_d3d11_present without fallback blit");

      trt_tfx_stats tstats{};
      trt_gpu_get_tfx_stats(&tstats);
      CHECK(tstats.enabled == 1 && tstats.active_pass == TRT_TFX_PASS_EASU_RCAS &&
                tstats.upscale_present_calls == 1 && tstats.easu_rcas_calls == 1 &&
                tstats.fallback_calls == 0,
            "tfx bridge: stats record active EASU_RCAS pass");

      g_tfx_upscale_result = -1;
      CHECK(((pres_t)tvt[8])(tfx_sc, 0, 0) == 0 &&
                g_tfx_upscale_calls == 2 && g_prepare_presents == 1,
            "tfx bridge: failed upscale_d3d11_present falls back to prepare_d3d11_present");
      trt_gpu_get_tfx_stats(&tstats);
      CHECK(tstats.fallback_calls == 1 && tstats.active_pass == TRT_TFX_PASS_NONE,
            "tfx bridge: fallback increments fallback_calls");

      trt_gpu_set_tfx_config(nullptr);
      CHECK(trt_gpu_tfx_is_enabled() == 0, "tfx bridge: override clears back to disabled");
      CHECK(((rb_t)tvt[13])(tfx_sc, 2, 2560, 1440, 87, 0) == 0 &&
                g_requested_width == 2560 && g_requested_height == 1440,
            "tfx bridge: ResizeBuffers restores native 2560x1440 once TFX is disabled");
      CHECK(((pres_t)tvt[8])(tfx_sc, 0, 0) == 0 &&
                g_tfx_upscale_calls == 2 && g_prepare_presents == 2,
            "tfx bridge: Present skips upscale_d3d11_present while TFX is disabled");
    }

    trt_gpu_set_tfx_config(nullptr);
    g_tfx_upscale_result = 0;
    hooks.width = 1280;
    hooks.height = 720;
    hooks.configure_d3d11_swapchain = nullptr;
    hooks.get_d3d11_backbuffer = nullptr;
    hooks.prepare_d3d11_present = nullptr;
    hooks.upscale_d3d11_present = nullptr;
    trt_gpu_set_hooks(&hooks);
  }

  printf("\nRESULT: %s\n", failures ? "FAILURES" : "ALL PASS");
  return failures ? 1 : 0;
}
