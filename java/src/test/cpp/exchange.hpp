#pragma once

#include <fcntl.h>
#include <unistd.h>

#include <cassert>
#include <cerrno>
#include <cstddef>
#include <string>
#include <string_view>

namespace quorumkit::test {

// Java has either left a replica open or closed it for a clean handoff.
// Take the same whole-file lock as FileChannel.tryLock() before loading.
template <class Action>
void WithLock(const char* path, bool expect_busy, Action action) {
  const int file = open(path, O_RDWR);
  assert(file >= 0);
  struct flock lock{};
  lock.l_type = F_WRLCK;
  lock.l_whence = SEEK_SET;

  const int result = fcntl(file, F_SETLK, &lock);
  if (expect_busy) {
    assert(result == -1 && (errno == EACCES || errno == EAGAIN));
  } else {
    assert(result == 0);
    action();
  }
  assert(close(file) == 0);
}

inline void TakeTurn(const char* path, const char* turn, void (*exchange)(std::size_t)) {
  WithLock(path, std::string_view(turn) == "locked", [&] { exchange(std::stoul(turn)); });
}

}  // namespace quorumkit::test
