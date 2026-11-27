#pragma once

#include <ghostty/vt.h>

#include <span>
#include <string_view>

namespace plainroot::terminal {

class Terminal {
 public:
  static void initialize_process();
  Terminal();
  ~Terminal();
  Terminal(const Terminal &) = delete;
  Terminal &operator=(const Terminal &) = delete;

  GhosttyTerminal get() const { return terminal_; }
  void feed(std::span<const uint8_t> bytes);
  void feed(std::string_view text);
  void scroll(int rows);
  void live_view();

 private:
  GhosttyTerminal terminal_ = nullptr;
};

}  // namespace plainroot::terminal
