#include "runtime_depot_source.h"

#include "../trt/engine_synthesizer.h"
#include "../trt/images.h"
#include "host_log.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <unordered_set>
#include <vector>

#include <unknwn.h>
#include <windows.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Web.Http.h>
#include <Windows.Web.Http.Filters.h>

namespace longan {
namespace {

namespace fs = std::filesystem;
using clock_type = std::chrono::steady_clock;
constexpr size_t max_dll_bytes = 16 * 1024 * 1024;

std::string source_url(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return {};
  char line[512]{};
  if (!file.getline(line, sizeof(line))) return {};
  std::string root(line);
  if (!root.empty() && root.back() == '\r') root.pop_back();
  if (!root.starts_with("https://") || root.find_first_of("?#@\\ \t") != std::string::npos)
    return {};
  while (root.size() > 8 && root.back() == '/') root.pop_back();
  return root.size() > 8 ? root : std::string{};
}

template <class Operation>
auto await_before(Operation op, clock_type::time_point deadline) {
  const auto remaining = deadline - clock_type::now();
  if (remaining > clock_type::duration::zero() &&
      op.wait_for(std::chrono::ceil<std::chrono::milliseconds>(remaining)) ==
          winrt::Windows::Foundation::AsyncStatus::Completed) return op.GetResults();
  op.Cancel();
  throw winrt::hresult_error(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
}

std::vector<u8> fetch_dll(const std::string& url, clock_type::time_point deadline) {
  using namespace winrt::Windows::Web::Http;
  using namespace winrt::Windows::Storage::Streams;
  using winrt::Windows::Foundation::Uri;
  using winrt::Windows::Foundation::IInspectable;
  const auto factory = winrt::get_activation_factory<winrt::Windows::Foundation::IActivationFactory>(
      RuntimeClass_Windows_Web_Http_Filters_HttpBaseProtocolFilter);
  const auto filter = factory.ActivateInstance<IInspectable>();
  const auto options = filter.as<::ABI::Windows::Web::Http::Filters::IHttpBaseProtocolFilter>();
  winrt::check_hresult(options->put_AllowAutoRedirect(false));
  winrt::check_hresult(options->put_AllowUI(false));
  HttpClient client(filter.as<Filters::IHttpFilter>());
  HttpRequestMessage request(HttpMethod::Get(), Uri(winrt::to_hstring(url)));
  auto response = await_before(client.SendRequestAsync(request, HttpCompletionOption::ResponseHeadersRead),
                               deadline);
  if (response.StatusCode() != HttpStatusCode::Ok) return {};
  DataReader reader(await_before(response.Content().ReadAsInputStreamAsync(), deadline));
  reader.InputStreamOptions(InputStreamOptions::Partial);
  std::vector<u8> bytes;
  while (const uint32_t count = await_before(reader.LoadAsync(64 * 1024), deadline)) {
    if (count > max_dll_bytes - bytes.size()) return {};
    const size_t start = bytes.size();
    bytes.resize(start + count);
    reader.ReadBytes(winrt::array_view<u8>(bytes.data() + start, bytes.data() + bytes.size()));
  }
  return bytes;
}

bool publish(const std::string& destination, const u8* bytes, size_t count) {
  std::error_code error;
  fs::create_directories(fs::path(destination).parent_path(), error);
  if (error) return false;
  const auto temporary = destination + ".part";
  std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
  file.write(reinterpret_cast<const char*>(bytes), static_cast<std::streamsize>(count));
  file.close();
  if (file && MoveFileExA(temporary.c_str(), destination.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
  fs::remove(temporary, error);
  return false;
}

std::vector<u8> read_source(const fs::path& source) {
  std::ifstream in(source, std::ios::binary | std::ios::ate);
  if (!in) return {};
  const auto size = in.tellg();
  if (size <= 0 || size > static_cast<std::streamoff>(max_dll_bytes)) return {};
  std::vector<u8> bytes(static_cast<size_t>(size));
  if (!in.seekg(0) || !in.read(reinterpret_cast<char*>(bytes.data()), size)) return {};
  return bytes;
}

}  // namespace

void prepare_launch_depot(const std::string& local_state, const trt_engine_profile& profile) {
  if (local_state.empty()) return;
  const fs::path root(local_state);
  const auto source = root / "runtime-depot-source";
  std::string mirror;
  bool mirror_loaded = false;
  const auto deadline = clock_type::now() + std::chrono::seconds(7);
  struct apartment {
    bool initialized = false;
    ~apartment() { if (initialized) winrt::uninit_apartment(); }
  } http_apartment;

  std::unordered_set<std::string> checked;
  for (const auto* modules : {&profile.startup_modules, &profile.imported_modules,
                             &profile.needs_runtimes}) {
    for (const auto& module : *modules) {
      std::string relative, destination;
      if (!trt_runtime_depot_paths(module.c_str(), &relative, &destination)) continue;
      if (!checked.insert(relative).second) continue;
      // A bundled DLL next to a reachable importer, or available through the
      // live VFS, retains precedence over the depot.
      if (std::any_of(profile.dependencies.begin(), profile.dependencies.end(),
            [&](const trt_import_dependency& edge) {
              return edge.module == module && edge.probe == trt_import_probe::bundled;
            })) continue;
      char existing[1024];
      if (trt_runtime_find_dll(module.c_str(), existing, sizeof(existing)) == 0 &&
          destination != existing) continue;
      if (trt_runtime_verify_depot_file(module.c_str(), destination.c_str())) {
        log_line(("depot: verified cache " + relative).c_str());
        continue;
      }
      auto bytes = read_source(source / fs::path(relative));
      if (bytes.empty()) {
        if (!mirror_loaded) {
          mirror = source_url(root / "runtime-depot-source.txt");
          mirror_loaded = true;
        }
        if (!mirror.empty() && clock_type::now() < deadline) {
          try {
            if (!http_apartment.initialized) {
              winrt::init_apartment(winrt::apartment_type::multi_threaded);
              http_apartment.initialized = true;
            }
            bytes = fetch_dll(mirror + '/' + relative, deadline);
          } catch (...) {}
        }
      }
      if (bytes.empty()) {
        log_line(("depot: source unavailable for " + relative).c_str());
      } else if (!trt_runtime_verify_depot_bytes(module.c_str(), bytes.data(), bytes.size())) {
        log_line(("depot: rejected " + relative + " (checksum or architecture)").c_str());
      } else if (publish(destination, bytes.data(), bytes.size())) {
        log_line(("depot: provisioned " + relative).c_str());
      } else {
        log_line(("depot: could not cache " + relative).c_str());
      }
    }
  }
}

}  // namespace longan
