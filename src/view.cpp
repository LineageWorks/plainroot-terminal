#include "view.hpp"
#include "kitty_paint.hpp"

#include <plainroot/ui/accessibility.h>
#include <fribidi.h>
#include <glib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <set>
#include <stdexcept>
#include <vector>

namespace plainroot::terminal {
namespace {

using Color = std::array<float, 4>;

Color color(GhosttyColorRgb rgb) { return {rgb.r / 255.F, rgb.g / 255.F, rgb.b / 255.F, 1.F}; }

GhosttyColorRgb terminal_color(const Color &color) {
  const auto channel = [](float value) {
    return static_cast<uint8_t>(std::lround(std::clamp(value, 0.F, 1.F) * 255.F));
  };
  return {channel(color[0]), channel(color[1]), channel(color[2])};
}

plainroot_render_command_v2 command(uint32_t type, float x, float y, float width, float height,
                                    const Color &color) {
  plainroot_render_command_v2 result{};
  result.struct_size = sizeof(result);
  result.base.struct_size = sizeof(result.base);
  result.base.type = type;
  result.base.x = x;
  result.base.y = y;
  result.base.width = width;
  result.base.height = height;
  std::ranges::copy(color, result.base.color);
  return result;
}

struct Cell {
  uint16_t col, row;
  float width;
  Color foreground;
  std::optional<Color> background;
  GhosttyStyleFlags flags;
  std::string text;
};

bool rtl_letter(std::string_view text) {
  if (text.empty()) return false;
  const auto type = fribidi_get_bidi_type(g_utf8_get_char(text.data()));
  return FRIBIDI_IS_LETTER(type) && FRIBIDI_IS_RTL(type);
}

size_t rtl_run_end(const std::vector<Cell> &cells, size_t begin) {
  const auto &first = cells[begin];
  size_t end = begin + 1;
  if (!rtl_letter(first.text)) return end;
  while (end < cells.size()) {
    const auto &next = cells[end];
    if (next.row != first.row || next.col != cells[end - 1].col + 1 ||
        next.flags != first.flags || next.foreground != first.foreground ||
        !rtl_letter(next.text)) break;
    ++end;
  }
  return end;
}

void publish_viewport_text(plainroot_ui_widget *surface, const std::vector<Cell> &cells,
                           float cell_width, float cell_height, float origin_x, float origin_y,
                           const plainroot_ui_rect_v1 &viewport,
                           const GhosttyRenderStateCursor &cursor) {
  constexpr size_t max_bytes = 1024 * 1024;
  const bool has_caret = cursor.viewport_has_value && cursor.visible;
  auto last = std::find_if(cells.rbegin(), cells.rend(),
                           [](const Cell &cell) { return !cell.text.empty(); });
  int last_row = last == cells.rend() ? -1 : last->row;
  if (has_caret) last_row = std::max(last_row, static_cast<int>(cursor.viewport_y));
  std::string text;
  std::vector<plainroot_ui_accessible_text_span_v1> spans;
  size_t caret = std::string::npos;
  const auto publish = [&] {
    const auto offset = caret == std::string::npos ? text.size() : caret;
    (void)plainroot_ui_widget_set_accessible_text_geometry_v1(
        surface, text.data(), text.size(), offset, spans.data(), spans.size());
  };
  const auto append = [&](std::string_view value, float x, int row, float width) {
    const auto start = static_cast<uint32_t>(text.size());
    text.append(value);
    const float y = origin_y + row * cell_height;
    const float visible_width = std::min(width, viewport.x + viewport.width - x);
    const float visible_height = std::min(cell_height, viewport.y + viewport.height - y);
    if (visible_width > 0 && visible_height > 0)
      spans.push_back({start, static_cast<uint32_t>(text.size()),
                       {sizeof(plainroot_ui_rect_v1), x, y, visible_width, visible_height}});
  };
  const auto pad = [&](unsigned begin, unsigned end, int row) {
    for (unsigned col = begin; col < end; ++col)
      append(" ", origin_x + col * cell_width, row, cell_width);
  };

  size_t index = 0, run_end = 0;
  float run_right = 0;
  unsigned col = 0;
  for (int row = 0; row <= last_row; ++row) {
    if (text.size() == max_bytes) return publish();
    if (row > 0) append("\n", origin_x + col * cell_width, row - 1, cell_width);
    col = 0;
    const bool caret_on_row = has_caret && row == cursor.viewport_y;
    for (; index < cells.size() && cells[index].row == row; ++index) {
      const auto &cell = cells[index];
      if (cell.text.empty()) continue;
      const auto padding = cell.col - std::min<unsigned>(col, cell.col);
      if (padding + cell.text.size() > max_bytes - text.size()) return publish();
      if (caret_on_row && caret == std::string::npos && cursor.viewport_x <= cell.col)
        caret = text.size() + cursor.viewport_x - std::min<unsigned>(col, cursor.viewport_x);
      pad(col, cell.col, row);
      const float logical_x = origin_x + cell.col * cell_width;
      if (index >= run_end) {
        run_end = rtl_run_end(cells, index);
        run_right = logical_x;
        for (size_t i = index; i < run_end; ++i) run_right += cells[i].width;
      }
      // Match the right-to-left glyph run produced by the renderer.
      run_right -= cell.width;
      append(cell.text, run_right, row, cell.width);
      col = cell.col + (cell.width > cell_width ? 2 : 1);
    }
    if (caret_on_row && caret == std::string::npos) {
      const auto padding = cursor.viewport_x - std::min<unsigned>(col, cursor.viewport_x);
      if (padding > max_bytes - text.size()) return publish();
      pad(col, cursor.viewport_x, row);
      col += padding;
      caret = text.size();
    }
  }
  publish();
}

struct Placement {
  uint32_t id;
  uint64_t generation;
  GhosttyImageLayer layer;
  int32_t col, row;
  uint32_t offset_x, offset_y, pixel_width, pixel_height, src_x, src_y, src_width, src_height;
};

}  // namespace

View::View(plainroot_toolkit_font_set *fonts) {
  std::vector<plainroot_render_text_font_source_v1> sources;
  for (size_t i = 0; i < plainroot_toolkit_font_set_face_count(fonts); ++i) {
    plainroot_toolkit_font_face_info_v1 face{};
    face.struct_size = sizeof(face);
    if (plainroot_toolkit_font_set_face_v1(fonts, i, &face)) {
      sources.push_back({sizeof(plainroot_render_text_font_source_v1), face.font_data,
                         face.font_data_size, face.face_index, nullptr, 0});
    }
  }
  const plainroot_render_text_context_options_v3 options{sizeof(options), sources.data(), sources.size()};
  text_.reset(plainroot_render_text_context_create_v3(&options));
  if (!set_font_size(default_font_size))
    throw std::runtime_error("terminal font metrics");

  if (ghostty_render_state_new(nullptr, &state_) == GHOSTTY_SUCCESS &&
      ghostty_render_state_row_iterator_new(nullptr, &rows_) == GHOSTTY_SUCCESS &&
      ghostty_render_state_row_cells_new(nullptr, &cells_) == GHOSTTY_SUCCESS &&
      ghostty_render_state_image_iterator_new(nullptr, &images_) == GHOSTTY_SUCCESS) return;
  ghostty_render_state_image_iterator_free(images_);
  ghostty_render_state_row_cells_free(cells_);
  ghostty_render_state_row_iterator_free(rows_);
  ghostty_render_state_free(state_);
  throw std::runtime_error("ghostty render state");
}

View::~View() {
  ghostty_render_state_image_iterator_free(images_);
  ghostty_render_state_row_cells_free(cells_);
  ghostty_render_state_row_iterator_free(rows_);
  ghostty_render_state_free(state_);
}

bool View::set_font_size(int size) {
  size = std::clamp(size, minimum_font_size, maximum_font_size);
  if (size == font_size_ && cell_width_ > 0) return true;
  const int previous = std::exchange(font_size_, size);
  auto em = shape("M");
  plainroot_render_text_metrics_v1 metrics{};
  metrics.struct_size = sizeof(metrics);
  if (!em || !plainroot_render_text_layout_metrics_v1(em.get(), &metrics) || metrics.advance_x <= 0) {
    font_size_ = previous;
    return false;
  }
  cell_width_ = std::ceil(metrics.advance_x);
  cell_height_ = std::ceil(std::max(static_cast<float>(font_size_ + 2),
                                    metrics.ascent + metrics.descent + metrics.line_gap));
  baseline_ = metrics.ascent + (cell_height_ - metrics.ascent - metrics.descent) / 2;
  glyphs_.clear();
  return true;
}

View::Text View::shape(std::string_view word, bool bold, bool rtl) const {
  const plainroot_render_text_layout_options_v2 options{
      sizeof(options), {sizeof(options.base), word.data(), static_cast<uint32_t>(word.size()),
      static_cast<float>(font_size_), rtl ? PLAINROOT_RENDER_TEXT_RTL : PLAINROOT_RENDER_TEXT_LTR, 0, nullptr},
      bold ? 700.F : 400.F, 0, 0};
  return {plainroot_render_text_layout_create_v2(text_.get(), &options),
          plainroot_render_text_layout_destroy};
}

plainroot_render_text_layout *View::glyph(std::string_view text, bool bold, bool rtl) {
  const auto key = std::tuple(std::string(text), bold, rtl);
  if (const auto found = glyphs_.find(key); found != glyphs_.end()) return found->second.get();
  if (glyphs_.size() >= 2048) glyphs_.clear();
  return glyphs_.emplace(key, shape(text, bold, rtl)).first->second.get();
}

const View::Texture *View::image(plainroot_toolkit_window *window, GhosttyKittyGraphics graphics,
                                const TextureKey &key) {
  if (const auto existing = textures_.find(key); existing != textures_.end())
    return &existing->second;
  const auto raw = ghostty_kitty_graphics_image(graphics, key.first);
  if (!raw) return nullptr;
  Texture texture{};
  GhosttyString pixels{};
  GhosttyKittyImageFormat format{};
  if (ghostty_kitty_graphics_image_get(raw, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_WIDTH, &texture.width) != GHOSTTY_SUCCESS ||
      ghostty_kitty_graphics_image_get(raw, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_HEIGHT, &texture.height) != GHOSTTY_SUCCESS ||
      ghostty_kitty_graphics_image_get(raw, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_FORMAT, &format) != GHOSTTY_SUCCESS ||
      ghostty_kitty_graphics_image_get(raw, GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_PIXELS, &pixels) != GHOSTTY_SUCCESS ||
      !texture.width || !texture.height) return nullptr;

  const size_t count = size_t(texture.width) * texture.height;
  std::vector<uint8_t> rgba;
  if (format == GHOSTTY_KITTY_IMAGE_FORMAT_RGB && pixels.len == count * 3) {
    rgba.resize(count * 4);
    for (size_t i = 0; i < count; ++i) {
      std::copy_n(pixels.ptr + i * 3, 3, rgba.data() + i * 4);
      rgba[i * 4 + 3] = 255;
    }
    pixels = {rgba.data(), rgba.size()};
  } else if (format != GHOSTTY_KITTY_IMAGE_FORMAT_RGBA || pixels.len != count * 4) {
    return nullptr;
  }
  const plainroot_toolkit_image_data_v1 data{sizeof(data), texture.width, texture.height,
                                             texture.width * 4, pixels.ptr, pixels.len};
  if (plainroot_toolkit_window_create_image_v1(window, &data, &texture.id, nullptr, 0) !=
      PLAINROOT_TOOLKIT_RESULT_OK) return nullptr;
  return &textures_.emplace(key, texture).first->second;
}

int View::draw(Terminal &terminal, plainroot_toolkit_window *window, plainroot_ui_context *ui,
               plainroot_ui_widget *surface, const plainroot_ui_rect_v1 &bounds,
               plainroot_render_command_list_v2 *commands, float scale) {
  const auto emit = [&](plainroot_render_command_v2 item) {
    auto &command = item.base;
    const float left = command.has_clip ? std::max(bounds.x, command.clip_x) : bounds.x;
    const float top = command.has_clip ? std::max(bounds.y, command.clip_y) : bounds.y;
    const float right = command.has_clip
        ? std::min(bounds.x + bounds.width, command.clip_x + command.clip_width)
        : bounds.x + bounds.width;
    const float bottom = command.has_clip
        ? std::min(bounds.y + bounds.height, command.clip_y + command.clip_height)
        : bounds.y + bounds.height;
    if (right <= left || bottom <= top) return 1;
    command.has_clip = 1;
    command.clip_x = left;
    command.clip_y = top;
    command.clip_width = right - left;
    command.clip_height = bottom - top;
    return plainroot_render_command_list_v2_emit(commands, &item);
  };
  Color foreground{}, background{};
  (void)plainroot_ui_context_theme_color_v5(ui, PLAINROOT_UI_COLOR_ON_SURFACE_V3, foreground.data());
  (void)plainroot_ui_context_theme_color_v5(ui, PLAINROOT_UI_COLOR_SURFACE_V3, background.data());
  const std::array defaults{foreground, background};
  if (!theme_defaults_ || *theme_defaults_ != defaults) {
    const auto fg = terminal_color(foreground);
    const auto bg = terminal_color(background);
    if (ghostty_terminal_set(terminal.get(), GHOSTTY_TERMINAL_OPT_COLOR_FOREGROUND,
                             &fg) == GHOSTTY_SUCCESS &&
        ghostty_terminal_set(terminal.get(), GHOSTTY_TERMINAL_OPT_COLOR_BACKGROUND,
                             &bg) == GHOSTTY_SUCCESS)
      theme_defaults_ = defaults;
  }
  GhosttyColorRgb current{};
  if (ghostty_terminal_get(terminal.get(), GHOSTTY_TERMINAL_DATA_COLOR_FOREGROUND,
                           &current) == GHOSTTY_SUCCESS)
    foreground = color(current);
  if (ghostty_terminal_get(terminal.get(), GHOSTTY_TERMINAL_DATA_COLOR_BACKGROUND,
                           &current) == GHOSTTY_SUCCESS)
    background = color(current);
  const float origin_x = bounds.x + grid_inset;
  const float origin_y = bounds.y + grid_inset;
  if (!emit(command(PLAINROOT_RENDER_COMMAND_RECTANGLE, bounds.x, bounds.y,
                    bounds.width, bounds.height, background))) return 0;
  if (ghostty_render_state_update(state_, terminal.get()) != GHOSTTY_SUCCESS) return 1;

  Color selection_background{}, selection_foreground{};
  (void)plainroot_ui_context_theme_color_v5(
      ui, PLAINROOT_UI_COLOR_PRIMARY_V3, selection_background.data());
  (void)plainroot_ui_context_theme_color_v5(
      ui, PLAINROOT_UI_COLOR_ON_PRIMARY_V3, selection_foreground.data());
  std::vector<Cell> visible;
  if (ghostty_render_state_get(state_, GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &rows_) != GHOSTTY_SUCCESS)
    return 1;
  uint16_t row = 0;
  while (ghostty_render_state_row_iterator_next(rows_)) {
    if (ghostty_render_state_row_get(rows_, GHOSTTY_RENDER_STATE_ROW_DATA_CELLS, &cells_) != GHOSTTY_SUCCESS) break;
    GhosttyRenderStateRowSelection selected{sizeof(selected), 0, 0};
    const bool row_selected = ghostty_render_state_row_get(rows_,
        GHOSTTY_RENDER_STATE_ROW_DATA_SELECTION, &selected) == GHOSTTY_SUCCESS;
    uint16_t col = 0;
    while (ghostty_render_state_row_cells_next(cells_)) {
      GhosttyColorRgb rgb{};
      GhosttyStyle style{};
      ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE, &style);
      Cell cell{col++, row, cell_width_, foreground, std::nullopt, style.flags, {}};
      if (ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR,
                                           &rgb) == GHOSTTY_SUCCESS) cell.background = color(rgb);
      if (ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR,
                                           &rgb) == GHOSTTY_SUCCESS) cell.foreground = color(rgb);
      if (style.flags & GHOSTTY_STYLE_FLAG_INVERSE) {
        const Color reverse = cell.background.value_or(background);
        cell.background = cell.foreground;
        cell.foreground = reverse;
      }
      if (!(style.flags & GHOSTTY_STYLE_FLAG_INVISIBLE)) {
        std::array<uint8_t, 256> bytes{};
        GhosttyBuffer utf8{bytes.data(), bytes.size(), 0};
        if (ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8,
                                             &utf8) == GHOSTTY_SUCCESS && utf8.len != 0) {
          const std::string_view grapheme(reinterpret_cast<const char *>(utf8.ptr), utf8.len);
          // Ghostty exports the image fragments for these cells separately.
          // Preserve the cell background and leave the placement marker undrawn.
          if (!kitty_image_placeholder(grapheme)) cell.text = grapheme;
          GhosttyCell raw{};
          GhosttyCellWide width{};
          if (ghostty_render_state_row_cells_get(cells_, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW,
                                                 &raw) == GHOSTTY_SUCCESS &&
              ghostty_cell_get(raw, GHOSTTY_CELL_DATA_WIDE, &width) == GHOSTTY_SUCCESS &&
              width == GHOSTTY_CELL_WIDE_WIDE) cell.width *= 2;
        }
      }
      if (row_selected && cell.col >= selected.start_x && cell.col <= selected.end_x) {
        cell.background = selection_background;
        cell.foreground = selection_foreground;
      }
      if (cell.background || !cell.text.empty()) visible.push_back(std::move(cell));
    }
    ++row;
  }

  std::vector<Placement> placements;
  GhosttyKittyGraphics graphics = nullptr;
  if (ghostty_terminal_get(terminal.get(), GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS,
                           &graphics) == GHOSTTY_SUCCESS &&
      ghostty_render_state_get(state_, GHOSTTY_RENDER_STATE_DATA_IMAGE_ITERATOR,
                               &images_) == GHOSTTY_SUCCESS) {
    while (ghostty_render_state_image_iterator_next(images_)) {
      Placement placement{};
      GhosttyImageProtocol protocol{};
      const GhosttyRenderStateImageData keys[]{
          GHOSTTY_RENDER_STATE_IMAGE_DATA_PROTOCOL, GHOSTTY_RENDER_STATE_IMAGE_DATA_IMAGE_ID,
          GHOSTTY_RENDER_STATE_IMAGE_DATA_IMAGE_GENERATION, GHOSTTY_RENDER_STATE_IMAGE_DATA_LAYER,
          GHOSTTY_RENDER_STATE_IMAGE_DATA_VIEWPORT_COL, GHOSTTY_RENDER_STATE_IMAGE_DATA_VIEWPORT_ROW,
          GHOSTTY_RENDER_STATE_IMAGE_DATA_CELL_OFFSET_X, GHOSTTY_RENDER_STATE_IMAGE_DATA_CELL_OFFSET_Y,
          GHOSTTY_RENDER_STATE_IMAGE_DATA_PIXEL_WIDTH, GHOSTTY_RENDER_STATE_IMAGE_DATA_PIXEL_HEIGHT,
          GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_X, GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_Y,
          GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_WIDTH, GHOSTTY_RENDER_STATE_IMAGE_DATA_SOURCE_HEIGHT};
      void *values[]{&protocol, &placement.id, &placement.generation, &placement.layer,
          &placement.col, &placement.row, &placement.offset_x, &placement.offset_y,
          &placement.pixel_width, &placement.pixel_height, &placement.src_x, &placement.src_y,
          &placement.src_width, &placement.src_height};
      if (ghostty_render_state_image_get_multi(images_, std::size(keys), keys, values, nullptr) ==
          GHOSTTY_SUCCESS && protocol == GHOSTTY_IMAGE_PROTOCOL_KITTY) placements.push_back(placement);
    }
  }

  std::set<TextureKey> used;
  const auto draw_images = [&](GhosttyImageLayer layer) {
    for (const auto &placement : placements) {
      if (placement.layer != layer || !placement.pixel_width || !placement.pixel_height) continue;
      const TextureKey key{placement.id, placement.generation};
      const auto *texture = image(window, graphics, key);
      if (!texture) continue;
      const auto uv = kitty_texture_uv(placement.src_x, placement.src_y, placement.src_width,
                                        placement.src_height, texture->width, texture->height);
      if (!uv) continue;
      used.insert(key);
      auto item = command(PLAINROOT_RENDER_COMMAND_IMAGE,
          origin_x + placement.col * cell_width_ + placement.offset_x / scale,
          origin_y + placement.row * cell_height_ + placement.offset_y / scale,
          placement.pixel_width / scale, placement.pixel_height / scale, {1, 1, 1, 1});
      item.image_id = texture->id;
      std::ranges::copy(*uv, item.uv);
      if (!emit(item)) return false;
    }
    return true;
  };
  if (!draw_images(GHOSTTY_IMAGE_LAYER_BELOW_BACKGROUND)) return 0;
  for (const auto &cell : visible) {
    if (cell.background && !emit(command(PLAINROOT_RENDER_COMMAND_RECTANGLE,
        origin_x + cell.col * cell_width_, origin_y + cell.row * cell_height_,
        cell_width_, cell_height_, *cell.background))) return 0;
  }
  if (!draw_images(GHOSTTY_IMAGE_LAYER_BELOW_TEXT)) return 0;
  for (size_t index = 0; index < visible.size();) {
    const size_t first = index;
    const auto &cell = visible[index++];
    if (cell.text.empty()) continue;
    const bool rtl = rtl_letter(cell.text);
    std::string text = cell.text;
    float width = cell.width;
    // Shape adjacent RTL letters together so joining and visual order are
    // resolved within their original group of terminal columns.
    const size_t run_end = rtl_run_end(visible, first);
    for (; index < run_end; ++index) {
      text += visible[index].text;
      width += visible[index].width;
    }
    auto *layout = glyph(text, (cell.flags & GHOSTTY_STYLE_FLAG_BOLD) != 0, rtl);
    if (!layout) continue;
    const float x = origin_x + cell.col * cell_width_;
    const float y = origin_y + cell.row * cell_height_;
    auto item = command(PLAINROOT_RENDER_COMMAND_TEXT_LAYOUT, x, y + baseline_, 0, 0, cell.foreground);
    item.layout = layout;
    item.base.has_clip = 1;
    item.base.clip_x = x;
    item.base.clip_y = y;
    item.base.clip_width = width;
    item.base.clip_height = cell_height_;
    if (!emit(item)) return 0;
    if (((cell.flags & GHOSTTY_STYLE_UNDERLINE_MASK) != 0) &&
        !emit(command(PLAINROOT_RENDER_COMMAND_RECTANGLE, x, y + baseline_ + 2,
                      width, 1, cell.foreground))) return 0;
  }
  if (!draw_images(GHOSTTY_IMAGE_LAYER_ABOVE_TEXT)) return 0;
  for (auto it = textures_.begin(); it != textures_.end();) {
    if (used.contains(it->first)) {
      ++it;
    } else {
      (void)plainroot_toolkit_window_destroy_image_v1(window, it->second.id, nullptr, 0);
      it = textures_.erase(it);
    }
  }
  GhosttyRenderStateCursor cursor{};
  cursor.size = sizeof(cursor);
  const bool has_cursor = ghostty_render_state_get(state_, GHOSTTY_RENDER_STATE_DATA_CURSOR,
                                                   &cursor) == GHOSTTY_SUCCESS;
  if (!has_cursor) cursor = {};
  publish_viewport_text(surface, visible, cell_width_, cell_height_,
                        origin_x, origin_y, bounds, cursor);
  if (has_cursor && cursor.visible && cursor.viewport_has_value) {
    Color ink = ghostty_render_state_get(state_, GHOSTTY_RENDER_STATE_DATA_COLOR_CURSOR,
                                         &current) == GHOSTTY_SUCCESS
        ? color(current) : foreground;
    const float x = origin_x + cursor.viewport_x * cell_width_;
    const float y = origin_y + cursor.viewport_y * cell_height_;
    const auto rectangle = [&](float left, float top, float width, float height) {
      return emit(command(PLAINROOT_RENDER_COMMAND_RECTANGLE, left, top,
                          width, height, ink));
    };
    switch (cursor.visual_style) {
      case GHOSTTY_CURSOR_STYLE_BAR:
        return rectangle(x, y, 2, cell_height_);
      case GHOSTTY_CURSOR_STYLE_BLOCK:
        ink[3] = .35F;
        return rectangle(x, y, cell_width_, cell_height_);
      case GHOSTTY_CURSOR_STYLE_BLOCK_HOLLOW:
        return rectangle(x, y, cell_width_, 1) &&
               rectangle(x, y + cell_height_ - 1, cell_width_, 1) &&
               rectangle(x, y, 1, cell_height_) &&
               rectangle(x + cell_width_ - 1, y, 1, cell_height_);
      default:
        return rectangle(x, y + cell_height_ - 2, cell_width_, 2);
    }
  }
  return 1;
}

}  // namespace plainroot::terminal
