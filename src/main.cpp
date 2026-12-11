#include "pty.hpp"
#include "view.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/image/image.h>
#include <plainroot/ui/accessibility.h>
#include <gio/gio.h>
#include <glib-unix.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

namespace plainroot::terminal {
namespace {

constexpr const char *app_id = "org.plainroot.Terminal";
constexpr size_t write_limit = 1024 * 1024;
constexpr size_t read_limit = 128 * 1024;

const char *_(const char *message) {
  return plainroot_i18n_gettext_v1("plainroot-terminal", message);
}

std::string hyprland_controller() {
  const auto *instance = g_getenv("HYPRLAND_INSTANCE_SIGNATURE");
  if (!instance || !*instance) return {};
  const std::filesystem::path name(instance);
  if (name != name.filename() || name == "." || name == "..") return {};
  const auto socket = std::filesystem::path(g_get_user_runtime_dir()) /
                      "hypr" / name / ".socket.sock";
  std::error_code error;
  if (!std::filesystem::is_socket(socket, error)) return {};
  g_autofree char *path = g_find_program_in_path("hyprctl");
  return path ? path : "";
}

GhosttyKey terminal_key(uint32_t key, gunichar &scalar) {
  switch (key) {
    case PLAINROOT_UI_KEY_TAB: return GHOSTTY_KEY_TAB;
    case PLAINROOT_UI_KEY_ENTER: return GHOSTTY_KEY_ENTER;
    case PLAINROOT_UI_KEY_SPACE: scalar = ' '; return GHOSTTY_KEY_SPACE;
    case PLAINROOT_UI_KEY_ESCAPE: return GHOSTTY_KEY_ESCAPE;
    case PLAINROOT_UI_KEY_BACKSPACE: return GHOSTTY_KEY_BACKSPACE;
    case PLAINROOT_UI_KEY_DELETE: return GHOSTTY_KEY_DELETE;
    case PLAINROOT_UI_KEY_INSERT: return GHOSTTY_KEY_INSERT;
    case PLAINROOT_UI_KEY_LEFT: return GHOSTTY_KEY_ARROW_LEFT;
    case PLAINROOT_UI_KEY_RIGHT: return GHOSTTY_KEY_ARROW_RIGHT;
    case PLAINROOT_UI_KEY_UP: return GHOSTTY_KEY_ARROW_UP;
    case PLAINROOT_UI_KEY_DOWN: return GHOSTTY_KEY_ARROW_DOWN;
    case PLAINROOT_UI_KEY_HOME: return GHOSTTY_KEY_HOME;
    case PLAINROOT_UI_KEY_END: return GHOSTTY_KEY_END;
    case PLAINROOT_UI_KEY_PAGE_UP: return GHOSTTY_KEY_PAGE_UP;
    case PLAINROOT_UI_KEY_PAGE_DOWN: return GHOSTTY_KEY_PAGE_DOWN;
    case PLAINROOT_UI_KEY_F2: return GHOSTTY_KEY_F2;
    case PLAINROOT_UI_KEY_COPY: scalar = 'c'; return GHOSTTY_KEY_C;
    case PLAINROOT_UI_KEY_PASTE: scalar = 'v'; return GHOSTTY_KEY_V;
    case PLAINROOT_UI_KEY_CUT: scalar = 'x'; return GHOSTTY_KEY_X;
    case PLAINROOT_UI_KEY_SELECT_ALL: scalar = 'a'; return GHOSTTY_KEY_A;
    default: break;
  }
  if (key >= PLAINROOT_UI_KEY_F1 && key <= PLAINROOT_UI_KEY_F12)
    return static_cast<GhosttyKey>(GHOSTTY_KEY_F1 + key - PLAINROOT_UI_KEY_F1);
  if (key >= PLAINROOT_UI_KEY_CHARACTER_BASE_V1)
    scalar = key - PLAINROOT_UI_KEY_CHARACTER_BASE_V1;
  if (scalar >= 'a' && scalar <= 'z')
    return static_cast<GhosttyKey>(GHOSTTY_KEY_A + scalar - 'a');
  if (scalar >= '0' && scalar <= '9')
    return static_cast<GhosttyKey>(GHOSTTY_KEY_DIGIT_0 + scalar - '0');
  return GHOSTTY_KEY_UNIDENTIFIED;
}

class Window {
 public:
  explicit Window(Pty &pty) : pty_(pty) {}
  ~Window() {
    for (const auto source : {read_source_, write_source_, child_source_})
      if (source) g_source_remove(source);
    ghostty_key_event_free(key_);
    ghostty_key_encoder_free(encoder_);
    plainroot_toolkit_app_bar_destroy(app_bar_);
  }
  void run(const char *font_family, int font_size) {
    std::array<char, 512> error{};
    const plainroot_toolkit_application_options_v1 app_options{sizeof(app_options), nullptr, 0};
    std::unique_ptr<plainroot_toolkit_application, decltype(&plainroot_toolkit_application_destroy)>
        app(plainroot_toolkit_application_create_v1(&app_options, error.data(), error.size()),
            plainroot_toolkit_application_destroy);
    if (!app) throw std::runtime_error(error.data());
    app_ = app.get();

    const auto *language = plainroot_i18n_language_tag_v1();
    const plainroot_toolkit_font_resolver_options_v1 options{
        sizeof(options), font_family ? font_family : "monospace", language, nullptr};
    const std::unique_ptr<plainroot_toolkit_font_set, decltype(&plainroot_toolkit_font_set_destroy)>
        fonts(plainroot_toolkit_font_set_create_v1(&options), plainroot_toolkit_font_set_destroy);
    if (!fonts) throw std::runtime_error("terminal font set");
    View view(fonts.get());
    if (!view.set_font_size(font_size)) throw std::runtime_error("terminal font size");
    initial_font_size_ = view.font_size();
    view_ = &view;
    const plainroot_toolkit_font_resolver_options_v1 chrome_options{
        sizeof(chrome_options), nullptr, language, nullptr};
    const std::unique_ptr<plainroot_toolkit_font_set, decltype(&plainroot_toolkit_font_set_destroy)>
        chrome_fonts(plainroot_toolkit_font_set_create_v1(&chrome_options),
                     plainroot_toolkit_font_set_destroy);
    plainroot_ui_context_options_v5 context{};
    context.struct_size = sizeof(context);
    context.base.struct_size = sizeof(context.base);
    context.base.base.struct_size = sizeof(context.base.base);
    context.base.base.base.struct_size = sizeof(context.base.base.base);
    auto &text = context.base.base.base.base;
    text.struct_size = sizeof(text);
    text.language = language;
    text.text_direction = plainroot_i18n_get_layout_direction_v1() == PLAINROOT_I18N_LAYOUT_DIRECTION_RTL
        ? PLAINROOT_UI_TEXT_RTL : PLAINROOT_UI_TEXT_LTR;

    ui_.reset(plainroot_toolkit_ui_context_create_with_fonts_v1(
        chrome_fonts ? chrome_fonts.get() : fonts.get(), &context));
    if (!ui_ || ghostty_key_encoder_new(nullptr, &encoder_) != GHOSTTY_SUCCESS ||
        ghostty_key_event_new(nullptr, &key_) != GHOSTTY_SUCCESS)
      throw std::runtime_error("terminal view initialization");
    auto *surface = plainroot_ui_box_create_v1(ui_.get(), PLAINROOT_UI_AXIS_VERTICAL, 0, 1);
    surface_ = surface;
    if (!surface || !build_chrome() ||
        plainroot_ui_widget_set_input_callbacks_v1(surface, input, committed, scroll, this) !=
            PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_set_render_callback_v1(surface, paint, this) != PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_set_accessibility_role_v1(surface, PLAINROOT_UI_WIDGET_TERMINAL) !=
            PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_set_accessible_text_v1(surface, "", 0, 0) != PLAINROOT_UI_RESULT_OK)
      throw std::runtime_error("terminal widget initialization");
    const auto *name = _("Terminal session");
    (void)plainroot_ui_widget_set_accessible_name_v1(surface, name, std::strlen(name));
    focus_surface();

    plainroot_toolkit_window_options_v1 window_options{};
    window_options.struct_size = sizeof(window_options);
    window_options.app_id = app_id;
    window_options.title = _("Terminal");
    window_options.initial_width = 900;
    window_options.initial_height = 560;
    window_options.minimum_width = 180;
    window_options.minimum_height = 100;
    window_options.ui_context = ui_.get();
    window_options.clear_color[3] = 1;
    (void)plainroot_toolkit_application_follow_active_theme_v1(
        app_, ui_.get(), nullptr, 0);
    if (plainroot_toolkit_window_create_v1(app_, &window_options, nullptr, nullptr,
                                         &window_, error.data(), error.size()) !=
        PLAINROOT_TOOLKIT_RESULT_OK) throw std::runtime_error(error.data());
    (void)plainroot_toolkit_window_set_keyboard_focus_callback_v1(
        window_, [](void *data, plainroot_toolkit_window *, uint32_t focused) {
          auto &self = *static_cast<Window *>(data);
          if (focused) self.focus_surface();
          else self.pasting_ = false;
        }, this);
    (void)plainroot_toolkit_window_set_ready_callback_v1(
        window_, [](void *data, plainroot_toolkit_window *) {
          static_cast<Window *>(data)->load_header_icon();
        }, this);

    if (ghostty_terminal_set(terminal_.get(), GHOSTTY_TERMINAL_OPT_USERDATA, this) != GHOSTTY_SUCCESS ||
        ghostty_terminal_set(terminal_.get(), GHOSTTY_TERMINAL_OPT_WRITE_PTY,
                             reinterpret_cast<const void *>(reply)) != GHOSTTY_SUCCESS)
      throw std::runtime_error("terminal request handler");
    read_source_ = g_unix_fd_add(pty_.descriptor(), GIOCondition(G_IO_IN | G_IO_HUP | G_IO_ERR),
                                readable, this);
    child_source_ = g_child_watch_add(pty_.child(), child_exited, this);
    const auto result = plainroot_toolkit_application_run_v1(app_, error.data(), error.size());
    if (result != PLAINROOT_TOOLKIT_RESULT_OK) throw std::runtime_error(error.data());
  }

 private:
  void focus_surface() {
    (void)plainroot_ui_widget_accessibility_perform_action_v1(
        surface_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
  }

  bool build_chrome() {
    const auto *title = _("Terminal");
    const auto *close = _("Close Terminal");
    const auto *floating = _("Toggle floating mode");
    hyprctl_ = hyprland_controller();
    plainroot_toolkit_app_bar_options_v2 options{};
    options.struct_size = sizeof(options);
    options.base = {sizeof(options.base), title,
                    static_cast<uint32_t>(std::strlen(title)), nullptr, 0};
    if (plainroot_toolkit_app_bar_create_v2(ui_.get(), &options, &app_bar_) !=
        PLAINROOT_TOOLKIT_RESULT_OK)
      return false;
    const plainroot_toolkit_app_bar_action_v2 actions[]{
        {sizeof(plainroot_toolkit_app_bar_action_v2), 1,
         PLAINROOT_UI_ICON_DESKTOP_WINDOWS, floating,
         static_cast<uint32_t>(std::strlen(floating)), 1,
         [](void *data, plainroot_ui_widget *) { static_cast<Window *>(data)->toggle_floating(); },
         this},
        {sizeof(plainroot_toolkit_app_bar_action_v2), 2,
         PLAINROOT_UI_ICON_CLOSE, close, static_cast<uint32_t>(std::strlen(close)), 1,
         [](void *data, plainroot_ui_widget *) {
           auto &self = *static_cast<Window *>(data);
           (void)plainroot_toolkit_window_request_close(self.window_);
         }, this},
    };
    const bool floating_supported = !hyprctl_.empty();
    auto *root = plainroot_ui_box_create_v1(ui_.get(), PLAINROOT_UI_AXIS_VERTICAL, 0, 1);
    return root && plainroot_toolkit_app_bar_set_actions_v2(
        app_bar_, nullptr, actions + (floating_supported ? 0 : 1),
        floating_supported ? 2U : 1U) == PLAINROOT_TOOLKIT_RESULT_OK &&
        plainroot_ui_widget_add_child_v1(root, plainroot_toolkit_app_bar_get_widget_v1(app_bar_)) ==
            PLAINROOT_UI_RESULT_OK &&
        plainroot_ui_widget_add_child_v1(root, surface_) == PLAINROOT_UI_RESULT_OK &&
        plainroot_ui_context_set_root_v1(ui_.get(), root) == PLAINROOT_UI_RESULT_OK;
  }

  void toggle_floating() {
    const auto request =
        "for _, window in pairs(hl.get_windows()) do if window.pid == " +
        std::to_string(getpid()) + " and window.class == 'org.plainroot.Terminal' then "
        "hl.dispatch(hl.dsp.window.float({action='toggle', window=window})); return end end";
    g_autoptr(GError) error = nullptr;
    g_autoptr(GSubprocess) command = g_subprocess_new(
        G_SUBPROCESS_FLAGS_STDOUT_SILENCE, &error, hyprctl_.c_str(), "eval",
        request.c_str(), nullptr);
    if (command != nullptr) {
      g_subprocess_wait_check_async(
          command, nullptr, [](GObject *object, GAsyncResult *result, gpointer) {
            g_autoptr(GError) error = nullptr;
            if (!g_subprocess_wait_check_finish(G_SUBPROCESS(object), result, &error) && error)
              std::fprintf(stderr, "plainroot-terminal: %s\n", error->message);
          }, nullptr);
    } else if (error) {
      std::fprintf(stderr, "plainroot-terminal: %s\n", error->message);
    }
    focus_surface();
  }

  void load_header_icon() {
    float surface[4]{};
    (void)plainroot_ui_context_theme_color_v5(ui_.get(), PLAINROOT_UI_COLOR_SURFACE_V3, surface);
    const bool dark = 0.2126F * surface[0] + 0.7152F * surface[1] +
                          0.0722F * surface[2] < 0.5F;
    const auto relative = std::filesystem::path("icons") /
        (dark ? "Plainroot-Dark" : "Plainroot-Light") /
        "48x48/apps/plainroot-terminal.png";
    const auto load = [&](const char *directory) {
      plainroot_image *raw = nullptr;
      const auto path = std::filesystem::path(directory) / relative;
      if (plainroot_image_load_file_v1(path.c_str(), &raw, nullptr, 0) !=
          PLAINROOT_IMAGE_RESULT_OK)
        return false;
      const std::unique_ptr<plainroot_image, decltype(&plainroot_image_destroy)> image(
          raw, plainroot_image_destroy);
      plainroot_image_data_v1 pixels{};
      pixels.struct_size = sizeof(pixels);
      if (plainroot_image_get_data_v1(image.get(), &pixels) != PLAINROOT_IMAGE_RESULT_OK)
        return false;
      const plainroot_toolkit_image_data_v1 data{sizeof(data), pixels.width, pixels.height,
          pixels.row_stride, pixels.rgba, pixels.byte_count};
      plainroot_render_image_id resource{};
      if (plainroot_toolkit_window_create_image_v1(window_, &data, &resource, nullptr, 0) !=
          PLAINROOT_TOOLKIT_RESULT_OK)
        return false;
      if (plainroot_toolkit_app_bar_set_brand_image_v1(
              app_bar_, resource, pixels.width, pixels.height) != PLAINROOT_TOOLKIT_RESULT_OK) {
        (void)plainroot_toolkit_window_destroy_image_v1(window_, resource, nullptr, 0);
        return false;
      }
      return true;
    };
    if (load(g_get_user_data_dir())) return;
    for (auto directories = g_get_system_data_dirs(); *directories; ++directories)
      if (load(*directories)) return;
  }

  void update_size(const plainroot_ui_rect_v1 &bounds) {
    plainroot_toolkit_window_state_v1 state{};
    state.struct_size = sizeof(state);
    if (plainroot_toolkit_window_get_state(window_, &state) == PLAINROOT_TOOLKIT_RESULT_OK &&
        state.scale > 0) scale_ = state.scale;
    const auto cells = [](float extent, float cell) {
      return static_cast<uint16_t>(std::clamp(std::floor((extent - 2 * grid_inset) / cell),
                                               1.F, 1000.F));
    };
    const auto pixel = [&](float extent) {
      return static_cast<uint16_t>(std::clamp(std::round(extent * scale_), 1.F, 65535.F));
    };
    const auto columns = cells(bounds.width, view_->cell_width());
    const auto rows = cells(bounds.height, view_->cell_height());
    const auto cell_width = pixel(view_->cell_width());
    const auto cell_height = pixel(view_->cell_height());
    if (std::array{columns, rows, cell_width, cell_height} == size_) return;
    if (ghostty_terminal_resize(terminal_.get(), columns, rows, cell_width, cell_height) ==
        GHOSTTY_SUCCESS) {
      size_ = {columns, rows, cell_width, cell_height};
      (void)pty_.resize(columns, rows, pixel(columns * view_->cell_width()),
                         pixel(rows * view_->cell_height()));
    }
  }

  static int paint(void *data, const plainroot_ui_rect_v1 *bounds, const plainroot_ui_theme_v1 *,
                   plainroot_render_command_list_v2 *commands) noexcept {
    auto &self = *static_cast<Window *>(data);
    try {
      self.grid_bounds_ = *bounds;
      self.update_size(*bounds);
      return self.view_->draw(self.terminal_, self.window_, self.ui_.get(), self.surface_,
                              *bounds, commands, self.scale_);
    } catch (const std::exception &error) {
      std::fprintf(stderr, "plainroot-terminal: %s\n", error.what());
      return 0;
    }
  }

  static gboolean readable(int fd, GIOCondition, void *data) {
    auto &self = *static_cast<Window *>(data);
    std::array<uint8_t, 16384> bytes{};
    size_t total = 0;
    bool done = false;
    while (total < read_limit) {
      const auto size = read(fd, bytes.data(), bytes.size());
      if (size > 0) {
        self.terminal_.feed(std::span(bytes.data(), static_cast<size_t>(size)));
        total += size;
      } else {
        if (size < 0 && errno == EINTR) continue;
        done = size == 0 || errno != EAGAIN;
        break;
      }
    }
    if (total) (void)plainroot_toolkit_window_request_redraw(self.window_);
    if (done) self.read_source_ = 0;
    return done ? G_SOURCE_REMOVE : G_SOURCE_CONTINUE;
  }

  static void child_exited(GPid, int, void *data) {
    auto &self = *static_cast<Window *>(data);
    self.child_source_ = 0;
    self.pty_.child_reaped();
    plainroot_toolkit_application_quit(self.app_);
  }

  bool flush() {
    while (write_offset_ < output_.size()) {
      const auto result = write(pty_.descriptor(), output_.data() + write_offset_,
                                output_.size() - write_offset_);
      if (result > 0) write_offset_ += result;
      else if (result < 0 && errno == EINTR) continue;
      else if (result < 0 && errno == EAGAIN) return false;
      else break;
    }
    output_.clear();
    write_offset_ = 0;
    return true;
  }

  void send(const uint8_t *bytes, size_t length) {
    if (!length) return;
    if (write_offset_) {
      output_.erase(0, write_offset_);
      write_offset_ = 0;
    }
    if (length > write_limit - output_.size()) return;
    output_.append(reinterpret_cast<const char *>(bytes), length);
    if (flush() || write_source_) return;
    write_source_ = g_unix_fd_add(pty_.descriptor(), GIOCondition(G_IO_OUT | G_IO_HUP | G_IO_ERR),
        [](int, GIOCondition condition, void *data) -> gboolean {
          auto &self = *static_cast<Window *>(data);
          if ((condition & (G_IO_HUP | G_IO_ERR)) == 0 && !self.flush()) return G_SOURCE_CONTINUE;
          self.write_source_ = 0;
          return G_SOURCE_REMOVE;
        }, this);
  }

  static void reply(GhosttyTerminal, void *data, const uint8_t *bytes, size_t length) noexcept {
    try { static_cast<Window *>(data)->send(bytes, length); }
    catch (const std::exception &) {}
  }

  void select_pointer(const plainroot_ui_event_v1 &event) {
    if (event.type == PLAINROOT_UI_EVENT_FOCUS_LOST ||
        (event.type == PLAINROOT_UI_EVENT_POINTER_UP && (event.x < 0 || event.y < 0))) {
      drag_anchor_.reset();
      return;
    }
    if (event.type != PLAINROOT_UI_EVENT_POINTER_DOWN &&
        event.type != PLAINROOT_UI_EVENT_POINTER_MOVE &&
        event.type != PLAINROOT_UI_EVENT_POINTER_UP) return;
    const auto cols = size_[0];
    const auto rows = size_[1];
    if (cols == 0 || rows == 0) return;
    const auto coordinate = [](float point, float cell, unsigned limit) {
      return static_cast<uint16_t>(
          std::clamp(std::floor(point / cell), 0.F, static_cast<float>(limit - 1)));
    };
    const GhosttyPoint position{GHOSTTY_POINT_TAG_VIEWPORT, {.coordinate = {
        coordinate(event.x - grid_bounds_.x - grid_inset, view_->cell_width(), cols),
        coordinate(event.y - grid_bounds_.y - grid_inset, view_->cell_height(), rows)}}};
    if (event.type == PLAINROOT_UI_EVENT_POINTER_DOWN) {
      clear_selection();
      GhosttyTrackedGridRef anchor = nullptr;
      if (ghostty_terminal_grid_ref_track(terminal_.get(), position, &anchor) == GHOSTTY_SUCCESS)
        drag_anchor_.reset(anchor);
      return;
    }
    if (!drag_anchor_) return;
    if (event.type == PLAINROOT_UI_EVENT_POINTER_MOVE) {
      GhosttySelection range{};
      if (ghostty_tracked_grid_ref_snapshot(drag_anchor_.get(), &range.start) == GHOSTTY_SUCCESS &&
          ghostty_terminal_grid_ref(terminal_.get(), position, &range.end) == GHOSTTY_SUCCESS)
        (void)ghostty_terminal_set(terminal_.get(), GHOSTTY_TERMINAL_OPT_SELECTION, &range);
    } else if (event.type == PLAINROOT_UI_EVENT_POINTER_UP) {
      drag_anchor_.reset();
    }
  }

  void clear_selection() {
    drag_anchor_.reset();
    GhosttySelection selection{};
    if (ghostty_terminal_get(terminal_.get(), GHOSTTY_TERMINAL_DATA_SELECTION, &selection) ==
        GHOSTTY_SUCCESS) {
      (void)ghostty_terminal_set(terminal_.get(), GHOSTTY_TERMINAL_OPT_SELECTION, nullptr);
      (void)plainroot_toolkit_window_request_redraw(window_);
    }
  }

  void copy_selection() {
    GhosttySelection selection{};
    if (ghostty_terminal_get(terminal_.get(), GHOSTTY_TERMINAL_DATA_SELECTION, &selection) !=
        GHOSTTY_SUCCESS) return;
    GhosttyFormatter handle = nullptr;
    if (ghostty_formatter_terminal_new(nullptr, &handle, terminal_.get()) != GHOSTTY_SUCCESS) return;
    const std::unique_ptr<GhosttyFormatterImpl, decltype(&ghostty_formatter_free)>
        formatter(handle, ghostty_formatter_free);
    constexpr bool unwrap = true;
    if (ghostty_formatter_set(handle, GHOSTTY_FORMATTER_OPT_SELECTION, &selection) != GHOSTTY_SUCCESS ||
        ghostty_formatter_set(handle, GHOSTTY_FORMATTER_OPT_UNWRAP, &unwrap) != GHOSTTY_SUCCESS) return;
    size_t length = 0;
    if (ghostty_formatter_format_buf(handle, nullptr, 0, &length) != GHOSTTY_OUT_OF_SPACE ||
        length == 0 || length > write_limit) return;
    std::vector<uint8_t> bytes(length);
    if (ghostty_formatter_format_buf(handle, bytes.data(), bytes.size(), &length) !=
        GHOSTTY_SUCCESS) return;
    const auto close = [](FILE *file) { (void)std::fclose(file); };
    const std::unique_ptr<FILE, decltype(close)> file(std::tmpfile(), close);
    if (file && std::fwrite(bytes.data(), 1, length, file.get()) == length &&
        std::fflush(file.get()) == 0)
      (void)plainroot_toolkit_application_set_clipboard_file_v1(
          app_, fileno(file.get()), length, nullptr, 0);
  }

  bool zoom(const plainroot_ui_event_v1 &event) {
    const auto modifier = event.modifiers & (PLAINROOT_UI_MODIFIER_CONTROL |
        PLAINROOT_UI_MODIFIER_ALT | PLAINROOT_UI_MODIFIER_SUPER);
    if (modifier != PLAINROOT_UI_MODIFIER_CONTROL ||
        event.key < PLAINROOT_UI_KEY_CHARACTER_BASE_V1) return false;
    const auto key = event.key - PLAINROOT_UI_KEY_CHARACTER_BASE_V1;
    int size = view_->font_size();
    if (key == '+' || key == '=') ++size;
    else if (key == '-' || key == '_') --size;
    else if (key == '0') size = initial_font_size_;
    else return false;
    (void)view_->set_font_size(size);
    return true;
  }

  static plainroot_ui_result_v1 input(void *data, plainroot_ui_widget *,
                                     const plainroot_ui_event_v1 *event, uint8_t *handled) noexcept {
    auto &self = *static_cast<Window *>(data);
    try {
      if (event->type != PLAINROOT_UI_EVENT_KEY_DOWN) {
        self.select_pointer(*event);
        if (event->type == PLAINROOT_UI_EVENT_POINTER_DOWN ||
            event->type == PLAINROOT_UI_EVENT_POINTER_UP ||
            (event->type == PLAINROOT_UI_EVENT_POINTER_MOVE && self.drag_anchor_))
          *handled = PLAINROOT_UI_EVENT_HANDLED;
        return PLAINROOT_UI_RESULT_OK;
      }
      if (self.zoom(*event)) {
        *handled = PLAINROOT_UI_EVENT_HANDLED;
      } else if (event->modifiers == PLAINROOT_UI_MODIFIER_SHIFT &&
          (event->key == PLAINROOT_UI_KEY_PAGE_UP || event->key == PLAINROOT_UI_KEY_PAGE_DOWN)) {
        const int page = std::max(1, static_cast<int>(self.size_[1]) - 1);
        self.terminal_.scroll(event->key == PLAINROOT_UI_KEY_PAGE_UP ? -page : page);
        *handled = PLAINROOT_UI_EVENT_HANDLED;
      } else if (event->key == PLAINROOT_UI_KEY_COPY &&
          event->modifiers == (PLAINROOT_UI_MODIFIER_CONTROL | PLAINROOT_UI_MODIFIER_SHIFT)) {
        self.copy_selection();
        *handled = PLAINROOT_UI_EVENT_HANDLED;
      } else if (event->key == PLAINROOT_UI_KEY_PASTE &&
          event->modifiers == (PLAINROOT_UI_MODIFIER_CONTROL | PLAINROOT_UI_MODIFIER_SHIFT)) {
        self.pasting_ = true;
        *handled = PLAINROOT_UI_EVENT_HANDLED;
      } else {
        self.pasting_ = false;
        self.clear_selection();
        self.encode(event->key, event->modifiers);
        *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT_NO_REDRAW;
      }
    } catch (const std::exception &) {
      return PLAINROOT_UI_RESULT_INVALID_ARGUMENT;
    }
    return PLAINROOT_UI_RESULT_OK;
  }

  void encode(uint32_t key, uint32_t modifiers) {
    gunichar scalar = 0;
    const GhosttyKey mapped = terminal_key(key, scalar);
    if (!scalar && mapped == GHOSTTY_KEY_UNIDENTIFIED) return;
    GhosttyMods mods = 0;
    if (modifiers & PLAINROOT_UI_MODIFIER_CONTROL) mods |= GHOSTTY_MODS_CTRL;
    if (modifiers & PLAINROOT_UI_MODIFIER_ALT) mods |= GHOSTTY_MODS_ALT;
    if (modifiers & PLAINROOT_UI_MODIFIER_SHIFT) mods |= GHOSTTY_MODS_SHIFT;
    if (modifiers & PLAINROOT_UI_MODIFIER_SUPER) mods |= GHOSTTY_MODS_SUPER;
    std::array<char, 8> utf8{};
    const auto length = scalar ? g_unichar_to_utf8((mods & GHOSTTY_MODS_SHIFT) ?
        g_unichar_toupper(scalar) : scalar, utf8.data()) : 0;
    ghostty_key_encoder_set_from_terminal(encoder_, terminal_.get());
    ghostty_key_event_set_action(key_, GHOSTTY_KEY_ACTION_PRESS);
    ghostty_key_event_set_key(key_, mapped);
    ghostty_key_event_set_mods(key_, mods);
    ghostty_key_event_set_unshifted_codepoint(key_, scalar);
    ghostty_key_event_set_utf8(key_, {reinterpret_cast<const uint8_t *>(utf8.data()),
                                    static_cast<size_t>(length)});
    std::array<uint8_t, 128> bytes{};
    size_t count = 0;
    if (ghostty_key_encoder_encode(encoder_, key_, bytes.data(), bytes.size(), &count) ==
        GHOSTTY_SUCCESS && count) {
      terminal_.live_view();
      send(bytes.data(), count);
    }
  }

  static plainroot_ui_result_v1 committed(void *data, plainroot_ui_widget *, const char *text,
                                         uint32_t length, uint8_t *handled) noexcept {
    auto &self = *static_cast<Window *>(data);
    try {
      self.clear_selection();
      self.terminal_.live_view();
      const auto *bytes = reinterpret_cast<const uint8_t *>(text);
      if (std::exchange(self.pasting_, false) && length <= write_limit) {
        GhosttyTerminalModeConfig mode{GHOSTTY_MODE_BRACKETED_PASTE, false};
        ghostty_terminal_get(self.terminal_.get(), GHOSTTY_TERMINAL_DATA_MODE, &mode);
        std::vector<uint8_t> encoded(length + 12);
        std::string paste(text, length);
        size_t used = 0;
        if (ghostty_paste_encode(paste.data(), length, mode.value, encoded.data(), encoded.size(), &used) ==
            GHOSTTY_SUCCESS) self.send(encoded.data(), used);
      } else {
        self.send(bytes, length);
      }
    } catch (const std::exception &) {
      return PLAINROOT_UI_RESULT_INVALID_ARGUMENT;
    }
    *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT;
    return PLAINROOT_UI_RESULT_OK;
  }

  static plainroot_ui_result_v1 scroll(void *data, plainroot_ui_widget *, float, float dy,
                                      uint8_t *handled) {
    auto &self = *static_cast<Window *>(data);
    if (dy != 0) {
      self.terminal_.scroll((dy < 0 ? -1 : 1) *
                           static_cast<int>(std::clamp(std::abs(dy) / 8, 1.F, 24.F)));
      *handled = PLAINROOT_UI_EVENT_HANDLED;
    }
    return PLAINROOT_UI_RESULT_OK;
  }

  Pty &pty_;
  Terminal terminal_;
  std::unique_ptr<plainroot_ui_context, decltype(&plainroot_ui_context_destroy)>
      ui_{nullptr, plainroot_ui_context_destroy};
  plainroot_toolkit_application *app_ = nullptr;
  plainroot_toolkit_window *window_ = nullptr;
  plainroot_toolkit_app_bar *app_bar_ = nullptr;
  plainroot_ui_widget *surface_ = nullptr;
  std::string hyprctl_;
  View *view_ = nullptr;
  int initial_font_size_ = default_font_size;
  plainroot_ui_rect_v1 grid_bounds_{};
  std::unique_ptr<GhosttyTrackedGridRefImpl, decltype(&ghostty_tracked_grid_ref_free)>
      drag_anchor_{nullptr, ghostty_tracked_grid_ref_free};
  GhosttyKeyEncoder encoder_ = nullptr;
  GhosttyKeyEvent key_ = nullptr;
  unsigned read_source_ = 0, write_source_ = 0, child_source_ = 0;
  std::string output_;
  size_t write_offset_ = 0;
  bool pasting_ = false;
  std::array<uint16_t, 4> size_{};
  float scale_ = 1;
};

int launch(const char *font_family, int font_size) {
  Pty pty(Shell::for_current_user());
  Terminal::initialize_process();
  Window(pty).run(font_family, font_size);
  return EXIT_SUCCESS;
}

}  // namespace
}  // namespace plainroot::terminal

int main(int argc, char **argv) {
  using namespace plainroot::terminal;
  plainroot_i18n_options_v1 options{};
  options.struct_size = sizeof(options);
  options.fallback_language_tag = "en-US";
  std::array<char, 512> error{};
  if (plainroot_i18n_initialize_v1(&options, error.data(), error.size()) != PLAINROOT_I18N_RESULT_OK ||
      plainroot_i18n_bind_domain_v1("plainroot-terminal", nullptr, error.data(), error.size()) !=
          PLAINROOT_I18N_RESULT_OK) {
    std::fprintf(stderr, "%s\n", error.data());
    return EXIT_FAILURE;
  }
  g_autofree char *family = nullptr;
  int size = default_font_size;
  const GOptionEntry entries[]{
      {"font-family", 0, 0, G_OPTION_ARG_STRING, &family,
       _("Monospace font family"), _("FAMILY")},
      {"font-size", 0, 0, G_OPTION_ARG_INT, &size,
       _("Initial text size in logical pixels (8–32)"), _("SIZE")},
      {},
  };
  g_autoptr(GOptionContext) arguments = g_option_context_new(nullptr);
  g_option_context_add_main_entries(arguments, entries, nullptr);
  g_autoptr(GError) argument_error = nullptr;
  if (!g_option_context_parse(arguments, &argc, &argv, &argument_error)) {
    std::fprintf(stderr, "%s\n", argument_error->message);
    return EXIT_FAILURE;
  }
  if (argc != 1 || size < minimum_font_size || size > maximum_font_size) {
    std::fprintf(stderr, "%s\n", _("Use --help for supported switches and text sizes."));
    return EXIT_FAILURE;
  }
  try { return launch(family, size); }
  catch (const std::exception &failure) {
    std::fprintf(stderr, "%s\n%s\n", _("Could not start Terminal."), failure.what());
    return EXIT_FAILURE;
  }
}
