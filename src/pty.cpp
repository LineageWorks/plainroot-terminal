#include "pty.hpp"

#include <glib.h>

#include <cerrno>
#include <chrono>
#include <system_error>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <pty.h>
#include <pwd.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace plainroot::terminal {
namespace {

[[noreturn]] void failure(int error) {
  throw std::system_error(error, std::generic_category());
}

void wait_for_child(pid_t child) {
  while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {}
}

}  // namespace

Shell Shell::for_current_user() {
  std::vector<char> buffer(16384);
  passwd account{};
  passwd *found = nullptr;
  int result;
  while ((result = getpwuid_r(getuid(), &account, buffer.data(), buffer.size(), &found)) == ERANGE &&
         buffer.size() < 1024 * 1024) {
    buffer.resize(buffer.size() * 2);
  }
  if (result != 0 || !found) failure(result == 0 ? ENOENT : result);
  Shell shell{account.pw_shell[0] ? account.pw_shell : "/bin/sh", account.pw_dir};
  if (!shell.path.starts_with('/') || !shell.home.starts_with('/')) failure(EINVAL);
  return shell;
}

Pty::Pty(const Shell &shell) {
  // Construct all exec inputs before fork. The child may only use
  // async-signal-safe operations until it executes the shell.
  char **env = g_get_environ();
  env = g_environ_setenv(env, "TERM", "xterm-256color", TRUE);
  env = g_environ_setenv(env, "COLORTERM", "truecolor", TRUE);
  env = g_environ_setenv(env, "SHELL", shell.path.c_str(), TRUE);
  const auto *program = shell.path.c_str();
  const auto *directory = shell.home.c_str();
  auto *name = const_cast<char *>(program);
  char *const args[] = {name, nullptr};
  int launch[2];
  if (pipe2(launch, O_CLOEXEC) < 0) {
    const auto error = errno;
    g_strfreev(env);
    failure(error);
  }
  winsize dimensions{24, 80, 0, 0};
  child_ = forkpty(&master_, nullptr, nullptr, &dimensions);
  if (child_ == 0) {
    close(launch[0]);
    if (chdir(directory) == 0) execve(program, args, env);
    const auto error = errno;
    const auto ignored = write(launch[1], &error, sizeof(error));
    (void)ignored;
    _exit(127);
  }
  const auto fork_error = errno;
  close(launch[1]);
  g_strfreev(env);
  if (child_ < 0) {
    close(launch[0]);
    failure(fork_error);
  }

  int error = 0;
  ssize_t count;
  do { count = read(launch[0], &error, sizeof(error)); } while (count < 0 && errno == EINTR);
  if (count < 0) error = errno;
  close(launch[0]);
  if (count == 0 &&
      fcntl(master_, F_SETFD, FD_CLOEXEC) == 0 &&
      fcntl(master_, F_SETFL, O_NONBLOCK) == 0) return;
  if (count == 0) error = errno;
  close(master_);
  kill(child_, SIGHUP);
  wait_for_child(child_);
  failure(error == 0 ? EIO : error);
}

Pty::~Pty() {
  close(master_);
  if (exited()) return;
  kill(child_, SIGHUP);
  using namespace std::chrono_literals;
  for (int attempt = 0; attempt < 20; ++attempt) {
    if (exited()) return;
    std::this_thread::sleep_for(10ms);
  }
  kill(child_, SIGKILL);
  wait_for_child(child_);
}

bool Pty::exited() {
  if (child_ < 0) return true;
  pid_t result;
  do { result = waitpid(child_, nullptr, WNOHANG); } while (result < 0 && errno == EINTR);
  if (result == child_ || (result < 0 && errno == ECHILD)) child_ = -1;
  return child_ < 0;
}

bool Pty::resize(uint16_t columns, uint16_t rows, uint16_t width_px, uint16_t height_px) const {
  winsize dimensions{rows, columns, width_px, height_px};
  return ioctl(master_, TIOCSWINSZ, &dimensions) == 0;
}

}  // namespace plainroot::terminal
