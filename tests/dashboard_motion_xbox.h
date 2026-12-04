// Optional Series S/X render benchmark. Enable only in an isolated development
// package with TRT_DASHBOARD_MOTION_BENCH. Never block the dashboard on a query.
#pragma once
#include "../src/host/dashboard_motion_store.h"
namespace longan::motion {
struct FrameTimer {
  using Query = winrt::com_ptr<ID3D11Query>;
  struct Measurement {
    Query freq, start, stop;
    int effect = 0;
    bool pending = false;
  };
  Measurement samples[4];
  unsigned index = 0;
  void begin(ID3D11Device* device, ID3D11DeviceContext* ctx, int id) {
    auto& s = samples[index];
    if (s.pending) {
      D3D11_QUERY_DATA_TIMESTAMP_DISJOINT freq{};
      UINT64 a = 0, b = 0;
      if (ctx->GetData(s.freq.get(), &freq, sizeof(freq), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
          ctx->GetData(s.start.get(), &a, sizeof(a), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
          ctx->GetData(s.stop.get(), &b, sizeof(b), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
        return;
      if (!freq.Disjoint && freq.Frequency && b >= a && s.effect > 0 && recorded[s.effect] < 40) {
        if (FILE* f = fopen((store_root + "/motion-gpu.csv").c_str(), "ab")) {
          fprintf(f, "%d,%.6f\n", s.effect, double(b - a) * 1000 / freq.Frequency);
          fclose(f);
          ++recorded[s.effect];
        }
      }
      s.pending = false;
    }
    if (recorded[id] >= 40)
      return;
    if (!s.freq) {
      D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
      if (FAILED(device->CreateQuery(&q, s.freq.put())))
        return;
      q.Query = D3D11_QUERY_TIMESTAMP;
      if (FAILED(device->CreateQuery(&q, s.start.put())) ||
          FAILED(device->CreateQuery(&q, s.stop.put()))) {
        s = {};
        return;
      }
    }
    measuring = true;
    s.effect = id;
    ctx->Begin(s.freq.get());
    ctx->End(s.start.get());
  }
  void finish(ID3D11DeviceContext* ctx) {
    auto& s = samples[index];
    if (measuring) {
      ctx->End(s.stop.get());
      ctx->End(s.freq.get());
      s.pending = true;
      measuring = false;
    }
    index = (index + 1) % 4;
  }
  bool measuring = false;
  int recorded[background_count]{};
};
}  // namespace longan::motion
