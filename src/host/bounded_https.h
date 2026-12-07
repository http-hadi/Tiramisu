#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace longan {

using https_clock = std::chrono::steady_clock;

// The caller initializes a WinRT apartment. A body is returned only after a
// complete HTTPS response within the byte limit and the shared deadline.
std::vector<std::uint8_t> fetch_bounded_https(const std::string& url, std::size_t limit,
                                             https_clock::time_point deadline);

}  // namespace longan
