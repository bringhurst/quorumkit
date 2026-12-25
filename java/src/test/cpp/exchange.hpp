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
inline void TakeTurn(const char* path, const char* turn, void (*exchange)(std::size_t)) {
  const int file = open(path, O_RDWR);
  assert(file >= 0);
  struct flock lock{};
  lock.l_type = F_WRLCK;
  lock.l_whence = SEEK_SET;

  const int result = fcntl(file, F_SETLK, &lock);
  if (std::string_view(turn) == "locked") {
    assert(result == -1 && (errno == EACCES || errno == EAGAIN));
  } else {
    assert(result == 0);
    exchange(std::stoul(turn));
  }
  assert(close(file) == 0);
}

}  // namespace quorumkit::test
