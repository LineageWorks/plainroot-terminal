#include "pty.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>

#include <poll.h>
#include <unistd.h>

using namespace plainroot::terminal;
using namespace std::chrono_literals;

int main() try {
  const auto account = Shell::for_current_user();
  if (!account.path.starts_with('/') || !account.home.starts_with('/'))
    throw std::runtime_error("missing account paths");
  bool rejected = false;
  try { Pty invalid({"/plainroot-test-shell-does-not-exist", "/"}); }
  catch (const std::exception &) { rejected = true; }
  if (!rejected) throw std::runtime_error("exec failure was not reported");
  Pty pty({"/bin/sh", "/"});
  if (!pty.resize(53, 17, 530, 340)) throw std::runtime_error("PTY resize failed");
  constexpr char input[] = "stty size; pwd; printf 'plainroot-%s\\n' \"$TERM\"; exit\n";
  const auto count = write(pty.descriptor(), input, sizeof(input) - 1);
  if (count != sizeof(input) - 1) throw std::runtime_error("shell input failed");
  std::string output;
  const auto deadline = std::chrono::steady_clock::now() + 4s;
  while (std::chrono::steady_clock::now() < deadline) {
    pollfd descriptor{pty.descriptor(), POLLIN, 0};
    if (poll(&descriptor, 1, 50) <= 0) continue;
    std::array<char, 512> buffer{};
    const auto got = read(pty.descriptor(), buffer.data(), buffer.size());
    if (got > 0) output.append(buffer.data(), got);
    else if (got == 0 || (errno != EAGAIN && errno != EINTR)) break;
  }
  if (!output.contains("17 53\r\n") || !output.contains("/\r\n") ||
      !output.contains("plainroot-xterm-256color\r\n"))
    throw std::runtime_error("unexpected shell output: " + output);
  while (!pty.exited() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(10ms);
  if (!pty.exited()) throw std::runtime_error("shell did not exit");
  return 0;
} catch (const std::exception &failure) {
  std::fprintf(stderr, "%s\n", failure.what());
  return 1;
}
