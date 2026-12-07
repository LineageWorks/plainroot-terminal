#pragma once

#include "vt.hpp"

#include <plainroot/toolkit/toolkit.h>

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace plainroot::terminal {

constexpr float grid_inset = 8;
constexpr int default_font_size = 14;
constexpr int minimum_font_size = 8;
constexpr int maximum_font_size = 32;

class View {
 public:
  explicit View(plainroot_toolkit_font_set *fonts);
  ~View();
  View(const View &) = delete;
  View &operator=(const View &) = delete;

  int draw(Terminal &terminal, plainroot_toolkit_window *window, plainroot_ui_context *ui,
           plainroot_ui_widget *surface, const plainroot_ui_rect_v1 &bounds,
           plainroot_render_command_list_v2 *commands, float scale);
  bool set_font_size(int size);
  int font_size() const { return font_size_; }
  float cell_width() const { return cell_width_; }
  float cell_height() const { return cell_height_; }

 private:
  using TextureKey = std::pair<uint32_t, uint64_t>;
  struct Texture { plainroot_render_image_id id; uint32_t width, height; };
  using Text = std::unique_ptr<plainroot_render_text_layout, decltype(&plainroot_render_text_layout_destroy)>;

  Text shape(std::string_view word, bool bold = false, bool rtl = false) const;
  plainroot_render_text_layout *glyph(std::string_view text, bool bold, bool rtl);
  const Texture *image(plainroot_toolkit_window *window, GhosttyKittyGraphics graphics,
                       const TextureKey &key);

  std::unique_ptr<plainroot_render_text_context, decltype(&plainroot_render_text_context_destroy)>
      text_{nullptr, plainroot_render_text_context_destroy};
  std::map<std::tuple<std::string, bool, bool>, Text> glyphs_;
  std::map<TextureKey, Texture> textures_;
  std::optional<std::array<std::array<float, 4>, 2>> theme_defaults_;
  GhosttyRenderState state_ = nullptr;
  GhosttyRenderStateRowIterator rows_ = nullptr;
  GhosttyRenderStateRowCells cells_ = nullptr;
  GhosttyRenderStateImageIterator images_ = nullptr;
  int font_size_ = default_font_size;
  float cell_width_ = 0, cell_height_ = 0, baseline_ = 0;
};

}  // namespace plainroot::terminal
