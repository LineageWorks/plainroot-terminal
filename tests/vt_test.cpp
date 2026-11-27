#include "vt.hpp"
#include "kitty_paint.hpp"

#include <array>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>

using namespace plainroot::terminal;

namespace {

void expect(bool value, const char *diagnostic) {
  if (!value) throw std::runtime_error(diagnostic);
}

std::string text(GhosttyTerminal terminal) {
  GhosttyFormatter raw{};
  expect(ghostty_formatter_terminal_new(nullptr, &raw, terminal) == GHOSTTY_SUCCESS,
         "create terminal formatter");
  const std::unique_ptr<std::remove_pointer_t<GhosttyFormatter>, decltype(&ghostty_formatter_free)>
      formatter(raw, ghostty_formatter_free);
  std::array<uint8_t, 8192> buffer{};
  size_t used = 0;
  expect(ghostty_formatter_format_buf(formatter.get(), buffer.data(), buffer.size(), &used) ==
      GHOSTTY_SUCCESS, "format terminal output");
  return {reinterpret_cast<const char *>(buffer.data()), used};
}

}  // namespace

int main() try {
  expect(kitty_image_placeholder("\U0010eeee\u0305\u0305") &&
      !kitty_image_placeholder("\u754c\u0305"), "treat Kitty marks as image data and keep ordinary text");
  const auto edge = kitty_texture_uv(0, 353, 486, 13, 486, 365);
  expect(edge && (*edge)[1] == 353.F / 365 && (*edge)[3] == 1.F &&
      !kitty_texture_uv(0, 365, 486, 13, 486, 365),
      "clip the last image slice to the texture and discard slices outside it");
  Terminal::initialize_process();
  Terminal terminal;
  expect(ghostty_terminal_resize(terminal.get(), 60, 10, 9, 18) == GHOSTTY_SUCCESS,
      "set render grid");
  terminal.feed("cafe\u0301 \u754c \U0001f469\u200d\U0001f4bb \u0645\u0631\u062d\u0628\u0627 \u05e9\u05dc\u05d5\u05dd\r\n");
  const auto unicode = text(terminal.get());
  expect(unicode.contains("cafe\u0301") && unicode.contains("\u754c") &&
      unicode.contains("\U0001f469\u200d\U0001f4bb") && unicode.contains("\u0645\u0631\u062d\u0628\u0627") &&
      unicode.contains("\u05e9\u05dc\u05d5\u05dd"), "preserve mixed Unicode and combining marks");

  terminal.feed("\x1b_Ga=T,f=24,i=1,s=1,v=1,c=1,r=1;/wAA\x1b\\");
  terminal.feed("\x1b_Ga=T,f=100,i=2,c=1,r=1;"
      "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP4z8AAAAMBAQDJ"
      "/pLvAAAAAElFTkSuQmCC\x1b\\");
  GhosttyKittyGraphics graphics{};
  expect(ghostty_terminal_get(terminal.get(), GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS, &graphics) ==
      GHOSTTY_SUCCESS && graphics, "retrieve graphics storage");
  expect(ghostty_kitty_graphics_image(graphics, 1), "read direct RGB image");
  const auto png = ghostty_kitty_graphics_image(graphics, 2);
  GhosttyString pixels{};
  expect(png && ghostty_kitty_graphics_image_get(png, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_PIXELS,
      &pixels) == GHOSTTY_SUCCESS && pixels.len == 4 && pixels.ptr[0] == 255 &&
      pixels.ptr[3] == 255, "decode direct PNG into a red RGBA pixel");

  GhosttyRenderState raw{};
  expect(ghostty_render_state_new(nullptr, &raw) == GHOSTTY_SUCCESS, "create render state");
  const std::unique_ptr<std::remove_pointer_t<GhosttyRenderState>, decltype(&ghostty_render_state_free)>
      state(raw, ghostty_render_state_free);
  GhosttyRenderStateImageIterator iterator{};
  expect(ghostty_render_state_image_iterator_new(nullptr, &iterator) == GHOSTTY_SUCCESS,
      "create image iterator");
  const std::unique_ptr<std::remove_pointer_t<GhosttyRenderStateImageIterator>,
                        decltype(&ghostty_render_state_image_iterator_free)>
      images(iterator, ghostty_render_state_image_iterator_free);
  expect(ghostty_render_state_update(state.get(), terminal.get()) == GHOSTTY_SUCCESS &&
      ghostty_render_state_get(state.get(), GHOSTTY_RENDER_STATE_DATA_IMAGE_ITERATOR, &iterator) ==
          GHOSTTY_SUCCESS && ghostty_render_state_image_iterator_next(iterator),
      "publish image placements for drawing");

  for (int i = 0; i < 12; ++i) terminal.feed("scroll\r\n");
  terminal.scroll(-5);
  expect(ghostty_terminal_resize(terminal.get(), 48, 12, 9, 18) == GHOSTTY_SUCCESS &&
      ghostty_render_state_update(state.get(), terminal.get()) == GHOSTTY_SUCCESS,
      "resize while viewing scrollback");
  terminal.live_view();
  terminal.feed("\x1b_Ga=d,d=I,i=1\x1b\\");
  expect(ghostty_terminal_get(terminal.get(), GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS, &graphics) ==
      GHOSTTY_SUCCESS && !ghostty_kitty_graphics_image(graphics, 1),
      "release terminal image data on delete");
  return 0;
} catch (const std::exception &failure) {
  std::fprintf(stderr, "%s\n", failure.what());
  return 1;
}
