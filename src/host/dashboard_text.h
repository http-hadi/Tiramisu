#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include <dwrite.h>
#include <winrt/base.h>

namespace longan {

// The dashboard redraws the same labels at the same sizes across many frames.
// Keep the cache bounded even on pages that show a stream of changing logs.
class dashboard_text_cache {
  struct entry {
    IDWriteTextFormat* format = nullptr;
    float width = 0, height = 0;
    DWRITE_TEXT_ALIGNMENT align{};
    DWRITE_PARAGRAPH_ALIGNMENT valign{};
    std::wstring text;
    winrt::com_ptr<IDWriteTextLayout> layout;
  };
  static constexpr size_t capacity = 512;
  std::array<entry, capacity> entries_;

 public:
  void clear() {
    for (auto& slot : entries_) slot = {};
  }

  IDWriteTextLayout* find(IDWriteTextFormat* format, float width, float height,
                          DWRITE_TEXT_ALIGNMENT align, DWRITE_PARAGRAPH_ALIGNMENT valign,
                          std::wstring_view text) {
    auto& slot = select(format, width, height, align, valign, text);
    return slot.format == format && slot.width == width && slot.height == height &&
                   slot.align == align && slot.valign == valign && slot.text == text
               ? slot.layout.get()
               : nullptr;
  }

  void remember(IDWriteTextFormat* format, float width, float height,
                DWRITE_TEXT_ALIGNMENT align, DWRITE_PARAGRAPH_ALIGNMENT valign,
                std::wstring_view text, const winrt::com_ptr<IDWriteTextLayout>& layout) {
    select(format, width, height, align, valign, text) =
        {format, width, height, align, valign, std::wstring(text), layout};
  }

 private:
  entry& select(IDWriteTextFormat* format, float width, float height,
                DWRITE_TEXT_ALIGNMENT align, DWRITE_PARAGRAPH_ALIGNMENT valign,
                std::wstring_view text) {
    size_t h = std::hash<std::wstring_view>{}(text);
    auto mix = [&](size_t value) { h ^= value + 0x9e3779b9u + (h << 6) + (h >> 2); };
    mix(reinterpret_cast<uintptr_t>(format) >> 4);
    mix(std::bit_cast<uint32_t>(width) >> 12);
    mix(std::bit_cast<uint32_t>(height) >> 12);
    mix(align);
    mix(valign);
    return entries_[h % capacity];
  }
};

} // namespace longan
