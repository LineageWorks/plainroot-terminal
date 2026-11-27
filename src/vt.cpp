#include "vt.hpp"

#include <plainroot/image/image.h>

#include <cstring>
#include <memory>
#include <stdexcept>

namespace plainroot::terminal {
namespace {

constexpr uint64_t image_storage_bytes = 24 * 1024 * 1024;
constexpr uint64_t maximum_png_pixels = 4 * 1024 * 1024;
constexpr uint64_t maximum_png_bytes = 8 * 1024 * 1024;

bool decode_png(void *, const GhosttyAllocator *allocator, const uint8_t *data,
                size_t length, GhosttySysImage *output) {
  if (length < 24 || length > maximum_png_bytes) return false;
  const auto dimension = [](const uint8_t *bytes) {
    return uint64_t(bytes[0]) << 24 | uint64_t(bytes[1]) << 16 |
           uint64_t(bytes[2]) << 8 | uint64_t(bytes[3]);
  };
  const auto width = dimension(data + 16);
  const auto height = dimension(data + 20);
  if (!width || !height || width * height > maximum_png_pixels) return false;
  plainroot_core_stream_reader *input = nullptr;
  if (plainroot_core_stream_reader_open_memory_v1(data, length, &input) != PLAINROOT_CORE_STREAM_OK)
    return false;
  const std::unique_ptr<plainroot_core_stream_reader,
                        decltype(&plainroot_core_stream_reader_release_v1)>
      reader(input, plainroot_core_stream_reader_release_v1);
  plainroot_image *raw = nullptr;
  if (plainroot_image_load_reader_v1(reader.get(), PLAINROOT_IMAGE_FORMAT_PNG,
                                     &raw, nullptr, 0) != PLAINROOT_IMAGE_RESULT_OK)
    return false;
  const std::unique_ptr<plainroot_image, decltype(&plainroot_image_destroy)>
      image(raw, plainroot_image_destroy);
  plainroot_image_data_v1 pixels{};
  pixels.struct_size = sizeof(pixels);
  if (plainroot_image_get_data_v1(image.get(), &pixels) != PLAINROOT_IMAGE_RESULT_OK)
    return false;
  const auto stride = size_t(pixels.width) * 4;
  const auto count = stride * pixels.height;
  auto *rgba = static_cast<uint8_t *>(ghostty_alloc(allocator, count));
  if (!rgba) return false;
  for (uint32_t row = 0; row < pixels.height; ++row)
    std::memcpy(rgba + row * stride, pixels.rgba + row * pixels.row_stride, stride);
  *output = {pixels.width, pixels.height, rgba, count};
  return true;
}

}  // namespace

void Terminal::initialize_process() {
  if (ghostty_sys_set(GHOSTTY_SYS_OPT_DECODE_PNG, reinterpret_cast<const void *>(decode_png)) !=
      GHOSTTY_SUCCESS)
    throw std::runtime_error("ghostty_sys_set(DECODE_PNG)");
}

Terminal::Terminal() {
  if (ghostty_terminal_new(nullptr, &terminal_, 80, 24) != GHOSTTY_SUCCESS)
    throw std::runtime_error("ghostty_terminal_new");
  const size_t scrollback_lines = 5000;
  const GhosttyTerminalModeConfig graphemes{GHOSTTY_MODE_GRAPHEME_CLUSTER, true};
  if (ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_KITTY_IMAGE_STORAGE_LIMIT,
                           &image_storage_bytes) == GHOSTTY_SUCCESS &&
      ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_LINES,
                           &scrollback_lines) == GHOSTTY_SUCCESS &&
      ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_MODE_DEFAULT, &graphemes) == GHOSTTY_SUCCESS &&
      ghostty_terminal_set(terminal_, GHOSTTY_TERMINAL_OPT_MODE, &graphemes) == GHOSTTY_SUCCESS) return;
  ghostty_terminal_free(terminal_);
  throw std::runtime_error("ghostty_terminal_set");
}

Terminal::~Terminal() { ghostty_terminal_free(terminal_); }

void Terminal::feed(std::span<const uint8_t> bytes) {
  ghostty_terminal_vt_write(terminal_, bytes.data(), bytes.size());
}

void Terminal::feed(std::string_view text) {
  feed({reinterpret_cast<const uint8_t *>(text.data()), text.size()});
}

void Terminal::scroll(int rows) {
  GhosttyTerminalScrollViewport viewport{};
  viewport.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_DELTA;
  viewport.value.delta = rows;
  (void)ghostty_terminal_scroll_viewport(terminal_, viewport);
}

void Terminal::live_view() {
  GhosttyTerminalScrollViewport viewport{};
  viewport.tag = GHOSTTY_TERMINAL_SCROLL_VIEWPORT_BOTTOM;
  (void)ghostty_terminal_scroll_viewport(terminal_, viewport);
}

}  // namespace plainroot::terminal
