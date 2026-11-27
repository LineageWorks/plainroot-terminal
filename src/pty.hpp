#pragma once

#include <cstdint>
#include <string>

#include <sys/types.h>

namespace plainroot::terminal {

struct Shell {
  std::string path;
  std::string home;
  static Shell for_current_user();
};

class Pty {
 public:
  explicit Pty(const Shell &shell);
  ~Pty();
  Pty(const Pty &) = delete;
  Pty &operator=(const Pty &) = delete;

  pid_t child() const { return child_; }
  void child_reaped() { child_ = -1; }
  int descriptor() const { return master_; }
  bool resize(uint16_t columns, uint16_t rows, uint16_t width_px, uint16_t height_px) const;
  bool exited();

 private:
  int master_ = -1;
  pid_t child_ = -1;
};

}  // namespace plainroot::terminal
