#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace plainroot::terminal {

inline bool kitty_image_placeholder(std::string_view cell) {
  return cell.starts_with("\xf4\x8e\xbb\xae"); // U+10EEEE
}

inline std::optional<std::array<float, 4>> kitty_texture_uv(
    uint32_t x, uint32_t y, uint32_t width, uint32_t height,
    uint32_t texture_width, uint32_t texture_height) {
  if (x >= texture_width || y >= texture_height || !width || !height) return std::nullopt;

  // Virtual placements round the source offset and size separately. Their
  // last row or column can extend a pixel past the image.
  const auto right = x + std::min(width, texture_width - x);
  const auto bottom = y + std::min(height, texture_height - y);
  return std::array{float(x) / texture_width, float(y) / texture_height,
                    float(right) / texture_width, float(bottom) / texture_height};
}

}  // namespace plainroot::terminal
