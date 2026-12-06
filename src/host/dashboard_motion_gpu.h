#pragma once
#include "dashboard_frame.h"
#include "dashboard_motion_flow.h"
#include "dashboard_motion_shaders.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <future>
#include <thread>
#include <winrt/base.h>
#ifdef TRT_DASHBOARD_MOTION_BENCH
#include "../../tests/dashboard_motion_xbox.h"
#endif
namespace longan::motion {
struct Parameters {
  float timeSize[4], low[4], high[4], surface[4], input[4];
  std::array<Flow::Vec, 96> flow;
};
static_assert(sizeof(Parameters) == 848);
class Renderer {
  template <class T>
  using Ptr = winrt::com_ptr<T>;
  struct ShaderCode {
    Ptr<ID3DBlob> vertex, scene, composite, tile, particle, point;
  };
  Ptr<ID3D11Device> owner;
  std::future<ShaderCode> shaderJob;
  Ptr<ID3D11VertexShader> vs, pointVS;
  Ptr<ID3D11PixelShader> ps, pointPS, copyPS, tilePS;
  Ptr<ID3D11Buffer> cb;
  Ptr<ID3D11SamplerState> sampler;
  Ptr<ID3D11BlendState> additive;
  Ptr<ID3D11RenderTargetView> target;
  Ptr<ID3D11ShaderResourceView> image;
  UINT width = 0, height = 0;
  bool ready = false, valid = false, wasMoving = false;
#ifdef TRT_DASHBOARD_MOTION_BENCH
  FrameTimer timer;
#endif
  Config previous;
  Flow fluid;
  double drawn = -100, lastTick = -1;
  float clock = 0, scalePenalty = 0, slow = 0, fast = 0;
  dashboard_background_clock cadence;
  std::array<float, 3> previousTint{};
  static Ptr<ID3DBlob> compile(const char* entry, const char* profile) {
    Ptr<ID3DBlob> code, error;
    if (FAILED(D3DCompile(shader_source, sizeof(shader_source) - 1, nullptr, nullptr, nullptr,
                          entry, profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.put(),
                          error.put()))) {
      if (error)
        log_line(static_cast<const char*>(error->GetBufferPointer()));
      return {};
    }
    return code;
  }
  static ShaderCode compile_shaders() {
    return {compile("screenVertex", "vs_5_0"), compile("scene", "ps_5_0"),
            compile("composite", "ps_5_0"), compile("tileComposite", "ps_5_0"),
            compile("particle", "vs_5_0"), compile("pointColor", "ps_5_0")};
  }
  bool init(ID3D11Device* d, const ShaderCode& shaders) {
    auto vertex = [&](const Ptr<ID3DBlob>& code, Ptr<ID3D11VertexShader>& out) {
      return code && SUCCEEDED(d->CreateVertexShader(code->GetBufferPointer(),
                                                     code->GetBufferSize(), nullptr, out.put()));
    };
    auto pixel = [&](const Ptr<ID3DBlob>& code, Ptr<ID3D11PixelShader>& out) {
      return code && SUCCEEDED(d->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(),
                                                    nullptr, out.put()));
    };
    if (!vertex(shaders.vertex, vs) || !pixel(shaders.scene, ps) ||
        !pixel(shaders.composite, copyPS) || !pixel(shaders.tile, tilePS) ||
        !vertex(shaders.particle, pointVS) || !pixel(shaders.point, pointPS))
      return false;
    D3D11_BUFFER_DESC b{};
    b.ByteWidth = sizeof(Parameters);
    b.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SAMPLER_DESC s{};
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    s.ComparisonFunc = D3D11_COMPARISON_NEVER;
    D3D11_BLEND_DESC blend{};
    auto& rt = blend.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = rt.DestBlend = rt.SrcBlendAlpha = D3D11_BLEND_ONE;
    rt.DestBlendAlpha = D3D11_BLEND_ZERO;
    rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    return SUCCEEDED(d->CreateBuffer(&b, nullptr, cb.put())) &&
           SUCCEEDED(d->CreateSamplerState(&s, sampler.put())) &&
           SUCCEEDED(d->CreateBlendState(&blend, additive.put()));
  }
  bool prepare(ID3D11Device* device) {
    if (owner.get() != device) {
      reset();
      owner.copy_from(device);
      try {
        // The worker compiles bytecode only, and owns its result. Losing the
        // device or shutting down can discard the future without joining.
        std::packaged_task<ShaderCode()> compileTask(compile_shaders);
        auto pending = compileTask.get_future();
        std::thread(std::move(compileTask)).detach();
        shaderJob = std::move(pending);
      } catch (...) {
        log_line("dashboard: could not start background shader compilation");
      }
    }
    if (shaderJob.valid() &&
        shaderJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      try {
        ready = init(device, shaderJob.get());
      } catch (...) {
        ready = false;
      }
      log_line(ready ? "dashboard: animated background shaders ready"
                     : "dashboard: animated background shaders unavailable");
    }
    return ready;
  }
  bool resize(UINT w, UINT h) {
    if (image && w == width && h == height)
      return true;
    Ptr<ID3D11Texture2D> tex;
    Ptr<ID3D11RenderTargetView> next;
    Ptr<ID3D11ShaderResourceView> view;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(owner->CreateTexture2D(&desc, nullptr, tex.put())) ||
        FAILED(owner->CreateRenderTargetView(tex.get(), nullptr, next.put())) ||
        FAILED(owner->CreateShaderResourceView(tex.get(), nullptr, view.put())))
      return false;
    target = std::move(next);
    image = std::move(view);
    width = w;
    height = h;
    valid = false;
    return true;
  }
  Parameters params(const Config& c, UINT vw, UINT vh, float phase, const float* theme, float scale,
                    bool moving) {
    static constexpr float colors[][6] = {{0, 0, 0, 0, 0, 0},
                                          {.46f, .53f, .69f, .95f, .93f, .99f},
                                          {.12f, .45f, .67f, .69f, .94f, 1},
                                          {.56f, .31f, .83f, .45f, .91f, .99f},
                                          {.71f, .22f, .1f, 1, .75f, .38f},
                                          {.11f, .45f, .32f, .65f, .96f, .72f}};
    Parameters p{};
    p.timeSize[0] = moving ? phase : 1.75f;
    p.timeSize[1] = float(vw);
    p.timeSize[2] = float(vh);
    p.timeSize[3] = float(c.effect);
    static constexpr int artist[] = {0, 5, 1, 4, 2, 3, 2, 5, 1, 3, 3, 4, 2, 5, 3, 2, 1, 2, 3, 1, 4};
    static constexpr float swatches[][3] = {
        {0, 0, 0},         {.93f, .91f, .98f}, {.23f, .85f, .96f},
        {.19f, .39f, .9f}, {.7f, .36f, .95f},  {.96f, .38f, .56f},
        {1.f, .65f, .21f}, {.18f, .83f, .55f}, {.22f, .24f, .3f}};
    const int palette = c.palette == 6 ? artist[c.effect] : c.palette;
    for (int i = 0; i < 3; i++) {
      p.low[i] =
          c.lowTint ? swatches[c.lowTint][i] : (palette ? colors[palette][i] : theme[i] * .68f);
      p.high[i] = c.highTint ? swatches[c.highTint][i]
                             : (palette ? colors[palette][i + 3] : .42f + theme[i] * .57f);
    }
    p.surface[0] = c.intensity * .01f;
    p.surface[1] = c.glow * .01f;
    p.surface[2] = c.distortion * .01f;
    p.surface[3] = c.frequency * .01f;
    p.input[0] = c.reactive && moving ? pointer_x : .5f;
    p.input[1] = c.reactive && moving ? pointer_y : .5f;
    p.input[2] = float(c.pixel) * scale;
    p.input[3] = float(c.density);
    if (c.effect == ether)
      p.flow = fluid.cells;
    return p;
  }
  void draw_points(ID3D11DeviceContext* ctx, const Config& c, int quality) {
    if (c.effect == particles || c.effect == vortex) {
      ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      ctx->VSSetShader(pointVS.get(), nullptr, 0);
      auto constants = cb.get();
      ctx->VSSetConstantBuffers(0, 1, &constants);
      ctx->PSSetShader(pointPS.get(), nullptr, 0);
      ctx->OMSetBlendState(additive.get(), nullptr, ~0u);
      ctx->DrawInstanced(4, std::min(c.density, 1024 << quality), 0, 0);
      ctx->OMSetBlendState(nullptr, nullptr, ~0u);
      ctx->VSSetShader(vs.get(), nullptr, 0);
      ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }
  }
  Ptr<ID3D11RenderTargetView> galleryTarget;
  Ptr<ID3D11ShaderResourceView> galleryView;
  Config galleryConfig;
  int galleryStart = -1;
  float galleryDrawn = -100;
  bool galleryMoving = false;
  bool create_gallery() {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 150 * 5;
    desc.Height = 100;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    Ptr<ID3D11Texture2D> tex;
    Ptr<ID3D11RenderTargetView> rt;
    Ptr<ID3D11ShaderResourceView> srv;
    if (FAILED(owner->CreateTexture2D(&desc, nullptr, tex.put())) ||
        FAILED(owner->CreateRenderTargetView(tex.get(), nullptr, rt.put())) ||
        FAILED(owner->CreateShaderResourceView(tex.get(), nullptr, srv.put())))
      return false;
    galleryTarget = std::move(rt);
    galleryView = std::move(srv);
    return true;
  }

 public:
  void reset() { *this = Renderer{}; }
  bool preparing() const { return shaderJob.valid(); }
  void suspend() {
    if (!target && !galleryTarget) return;
    target = nullptr;
    image = nullptr;
    galleryTarget = nullptr;
    galleryView = nullptr;
    galleryStart = -1;
    lastTick = -1;
    valid = false;
  }
  void gallery(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11RenderTargetView* back, UINT w,
               UINT h, float t, const float* theme, bool animate) {
    if (gallery_page < 1) {
      galleryTarget = nullptr;
      galleryView = nullptr;
      galleryStart = -1;
      return;
    }
    if (!prepare(device) || (!galleryTarget && !create_gallery()))
      return;
    Config c = session.current();
    const bool moving = animate && !reduced();
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->OMSetBlendState(nullptr, nullptr, ~0u);
    ctx->RSSetState(nullptr);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs.get(), nullptr, 0);
    if (galleryStart != gallery_page || !(galleryConfig == c) || moving != galleryMoving ||
        (moving && t - galleryDrawn >= 1.f / (focused ? 12 : 3))) {
      galleryStart = gallery_page;
      galleryDrawn = t;
      galleryConfig = c;
      galleryMoving = moving;
      auto targetView = galleryTarget.get();
      ctx->OMSetRenderTargets(1, &targetView, nullptr);
      auto constants = cb.get();
      ctx->PSSetConstantBuffers(0, 1, &constants);
      for (int i = 0; i < 5; i++) {
        c.effect = gallery_page + i;
        D3D11_VIEWPORT tile{150.f * i, 0, 150, 100, 0, 1};
        ctx->RSSetViewports(1, &tile);
        auto p =
            params(c, 150, 100, t * c.speed * .01f * (c.reverse ? -1.f : 1.f), theme, .5f, moving);
        ctx->UpdateSubresource(cb.get(), 0, nullptr, &p, 0, 0);
        ctx->PSSetShader(ps.get(), nullptr, 0);
        ctx->Draw(3, 0);
        c.density = std::min(galleryConfig.density, 256);
        draw_points(ctx, c, 0);
      }
    }
    ctx->OMSetRenderTargets(1, &back, nullptr);
    auto srv = galleryView.get();
    auto smp = sampler.get();
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetSamplers(0, 1, &smp);
    ctx->PSSetShader(tilePS.get(), nullptr, 0);
    for (int i = 0; i < 5; i++) {
      D3D11_VIEWPORT viewport{
          (40 + i * 157) * w / 1440.f, 626 * h / 810.f, 145 * w / 1440.f, 100 * h / 810.f, 0, 1};
      ctx->RSSetViewports(1, &viewport);
      Parameters p{};
      p.timeSize[3] = float(i);
      ctx->UpdateSubresource(cb.get(), 0, nullptr, &p, 0, 0);
      auto constants = cb.get();
      ctx->PSSetConstantBuffers(0, 1, &constants);
      ctx->Draw(3, 0);
    }
    srv = nullptr;
    ctx->PSSetShaderResources(0, 1, &srv);
    D3D11_VIEWPORT full{0, 0, float(w), float(h), 0, 1};
    ctx->RSSetViewports(1, &full);
  }
  bool draw(ID3D11Device* device, ID3D11DeviceContext* ctx, ID3D11RenderTargetView* back, UINT w,
            UINT h, double t, const float* theme, bool animate, xbox_console_generation generation) {
    const Config c = session.current();
    if (c.effect == classic) {
      suspend();
      return false;
    }
    if (!w || !h || !prepare(device))
      return false;
    const float elapsed = lastTick < 0 ? 0 : float(std::max(0.0, t - lastTick));
    lastTick = t;
    if (c.adaptive && focused && elapsed > 0 && elapsed < .15f) {
      if (elapsed > .039f) {
        slow += elapsed;
        fast = 0;
      } else if (elapsed < .023f) {
        fast += elapsed;
        slow = 0;
      }
      if (slow > 1) {
        scalePenalty = std::min(2.f, scalePenalty + 1);
        slow = 0;
      }
      if (fast > 8) {
        scalePenalty = std::max(0.f, scalePenalty - 1);
        fast = 0;
      }
    }
    int quality = std::max(0, c.quality - (c.adaptive ? int(scalePenalty) : 0));
    float scale = quality == 2 ? .8f : quality == 1 ? .55f : .35f;
    const auto budget = dashboard_background_extent(generation, w, h);
    if (!resize(std::max(1u, UINT(budget.width * scale)),
                std::max(1u, UINT(budget.height * scale))))
      return false;
    bool moving = animate && !reduced();
    if (moving)
      clock += std::min(elapsed, .1f) * (c.speed * .01f) * (c.reverse ? -1.f : 1.f);
    const std::array<float, 3> tint{theme[0], theme[1], theme[2]};
    const bool changed = !valid || moving != wasMoving || !(c == previous) ||
                         tint != previousTint;
    const unsigned fps = moving ? dashboard_background_fps(generation, c.fps, focused) : 0;
    const bool refresh = cadence.refresh(t, fps, changed);
    auto bind = [&](ID3D11RenderTargetView* rt, UINT vw, UINT vh) {
      D3D11_VIEWPORT vp{0, 0, float(vw), float(vh), 0, 1};
      ctx->RSSetViewports(1, &vp);
      ctx->OMSetRenderTargets(1, &rt, nullptr);
    };
    ctx->RSSetState(nullptr);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->OMSetBlendState(nullptr, nullptr, ~0u);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->GSSetShader(nullptr, nullptr, 0);
    ctx->HSSetShader(nullptr, nullptr, 0);
    ctx->DSSetShader(nullptr, nullptr, 0);
    ctx->VSSetShader(vs.get(), nullptr, 0);
    if (refresh) {
      if (c.effect == ether && moving)
        fluid.tick(float(std::clamp(t - drawn, 0.0, .1)), clock, c.reactive ? pointer_x : .5f,
                   c.reactive ? pointer_y : .5f);
      auto p = params(c, width, height, clock, theme, float(width) / w, moving);
      ctx->UpdateSubresource(cb.get(), 0, nullptr, &p, 0, 0);
      auto constants = cb.get();
      ctx->PSSetConstantBuffers(0, 1, &constants);
#ifdef TRT_DASHBOARD_MOTION_BENCH
      timer.begin(device, ctx, c.effect);
#endif
      bind(target.get(), width, height);
      ctx->PSSetShader(ps.get(), nullptr, 0);
      ctx->Draw(3, 0);
      draw_points(ctx, c, quality);
#ifdef TRT_DASHBOARD_MOTION_BENCH
      timer.finish(ctx);
#endif
      previous = c;
      previousTint = tint;
      drawn = t;
      valid = true;
      wasMoving = moving;
    }
    bind(back, w, h);
    auto srv = image.get();
    auto smp = sampler.get();
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetSamplers(0, 1, &smp);
    ctx->PSSetShader(copyPS.get(), nullptr, 0);
    ctx->Draw(3, 0);
    srv = nullptr;
    ctx->PSSetShaderResources(0, 1, &srv);
    return true;
  }
};
inline Renderer gpu;
}  // namespace longan::motion
