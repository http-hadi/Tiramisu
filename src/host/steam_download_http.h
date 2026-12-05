#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Web.Http.h>

namespace longan {

// A download worker owns one HTTP client and reuses it for the depot manifests
// and chunks. The completion callback owns only the small wait state.
class steam_download_http {
  winrt::Windows::Web::Http::HttpClient client_;

  template <class Operation, class Cancelled>
  static bool await(Operation& operation, Cancelled cancelled, std::string* error) {
    using winrt::Windows::Foundation::AsyncStatus;
    struct completion {
      std::mutex mutex;
      std::condition_variable signal;
      bool finished = false;
    };
    auto state = std::make_shared<completion>();
    operation.Completed([state](const auto&, AsyncStatus) {
      {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->finished = true;
      }
      state->signal.notify_one();
    });

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    std::unique_lock<std::mutex> lock(state->mutex);
    while (!state->finished) {
      lock.unlock();
      const auto now = std::chrono::steady_clock::now();
      const bool stop = cancelled();
      if (stop || now >= deadline) {
        try { operation.Cancel(); } catch (...) {}
        *error = stop ? "Download cancelled" : "Steam CDN request timed out";
        return false;
      }
      lock.lock();
      state->signal.wait_until(lock,
          std::min(deadline, now + std::chrono::milliseconds(100)),
          [&] { return state->finished; });
    }
    return true;
  }

 public:
  template <class Cancelled>
  bool get(const std::wstring& url, std::vector<uint8_t>* out,
           std::string* error, Cancelled cancelled) {
    using namespace winrt::Windows::Web::Http;
    using winrt::Windows::Storage::Streams::DataReader;
    out->clear();
    if (cancelled()) {
      *error = "Download cancelled";
      return false;
    }
    try {
      auto request = client_.GetAsync(winrt::Windows::Foundation::Uri(url),
                                      HttpCompletionOption::ResponseHeadersRead);
      if (!await(request, cancelled, error)) return false;
      auto response = request.GetResults();
      if (!response.IsSuccessStatusCode()) {
        *error = "HTTP " + std::to_string(static_cast<int>(response.StatusCode()));
        return false;
      }
      auto content = response.Content().ReadAsBufferAsync();
      if (!await(content, cancelled, error)) return false;
      const auto bytes = content.GetResults();
      if (!bytes.Length()) {
        *error = "Steam CDN returned an empty response";
        return false;
      }
      auto reader = DataReader::FromBuffer(bytes);
      out->resize(bytes.Length());
      reader.ReadBytes(*out);
      return true;
    } catch (const winrt::hresult_error& e) {
      char code[48];
      // A URL or WinRT error message can include a depot authorization token.
      snprintf(code, sizeof(code), "Steam CDN error 0x%08x", unsigned(e.code().value));
      *error = code;
    } catch (...) {
      *error = "Steam CDN download failed";
    }
    out->clear();
    return false;
  }
};

} // namespace longan
