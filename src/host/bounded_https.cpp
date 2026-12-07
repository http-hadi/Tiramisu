#include "bounded_https.h"

#include <unknwn.h>
#include <windows.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Web.Http.h>
#include <winrt/windows.web.http.headers.h>
#include <Windows.Web.Http.Filters.h>

namespace longan {
namespace {

template <class Operation>
auto await_before(Operation op, https_clock::time_point deadline) {
  const auto remaining = deadline - https_clock::now();
  if (remaining > https_clock::duration::zero() &&
      op.wait_for(std::chrono::ceil<std::chrono::milliseconds>(remaining)) ==
          winrt::Windows::Foundation::AsyncStatus::Completed) return op.GetResults();
  op.Cancel();
  throw winrt::hresult_error(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
}

}  // namespace

std::vector<std::uint8_t> fetch_bounded_https(const std::string& url, std::size_t limit,
                                             https_clock::time_point deadline) {
  if (!url.starts_with("https://") || https_clock::now() >= deadline) return {};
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
  const auto length = response.Content().Headers().ContentLength();
  if (length && length.Value() > limit) return {};
  DataReader reader(await_before(response.Content().ReadAsInputStreamAsync(), deadline));
  reader.InputStreamOptions(InputStreamOptions::Partial);
  std::vector<std::uint8_t> bytes;
  while (const uint32_t count = await_before(reader.LoadAsync(64 * 1024), deadline)) {
    if (count > limit - bytes.size()) return {};
    const size_t start = bytes.size();
    bytes.resize(start + count);
    reader.ReadBytes(winrt::array_view<std::uint8_t>(bytes.data() + start, bytes.data() + bytes.size()));
  }
  return bytes;
}

}  // namespace longan
