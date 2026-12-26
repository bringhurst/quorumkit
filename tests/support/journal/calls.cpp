#include "calls.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cassert>
#include <cerrno>
#include <cstdio>

#include "watch.hpp"

namespace quorumkit {
namespace {

using test::Call;
using test::Fault;
using test::watch;

Fault Before(Call call) { return watch.before ? watch.before(call) : Fault::kNone; }

void After(Call call) {
  if (watch.after) {
    const int error = errno;
    watch.after(call);
    errno = error;
  }
}

ssize_t Write(Call call, int fd, size_t size, auto send) {
  switch (Before(call)) {
    case Fault::kFail:
      errno = ENOSPC;
      return -1;
    case Fault::kInterrupt:
      errno = EINTR;
      return -1;
    case Fault::kZero:
      return 0;
    case Fault::kShort:
      assert(size > 1);
      size /= 2;
      break;
    case Fault::kNone:
      break;
  }

  const auto count = send(size);
  if (count > 0) {
    assert(watch.pending == -1 || watch.pending == fd);
    watch.pending = fd;
    watch.written += count;
  }
  After(call);
  return count;
}

int Run(Call call, auto action) {
  if (Before(call) == Fault::kFail) {
    errno = EIO;
    return -1;
  }

  const int result = action();
  After(call);
  return result;
}

int Sync(int fd, auto action) {
  struct stat file{};
  assert(fstat(fd, &file) == 0);
  if (S_ISDIR(file.st_mode)) {
    ++watch.directory_syncs;
    return Run(Call::kDirectorySync, action);
  }

  ++watch.file_syncs;
  const int result = Run(Call::kFileSync, action);
  if (result == 0) {
    assert(watch.pending == -1 || watch.pending == fd);
    watch.pending = -1;
    watch.synced = watch.written;
  }
  return result;
}

}  // namespace

namespace storage {

ssize_t pread(int fd, void* data, size_t size, off_t offset) {
  const auto count = ::pread(fd, data, size, offset);
  if (count > 0) {
    watch.read += count;
  }
  return count;
}

ssize_t write(int fd, const void* data, size_t size) {
  return Write(Call::kWrite, fd, size, [&](size_t n) { return ::write(fd, data, n); });
}

ssize_t pwrite(int fd, const void* data, size_t size, off_t offset) {
  return Write(Call::kAppend, fd, size, [&](size_t n) { return ::pwrite(fd, data, n, offset); });
}

int fsync(int fd) {
  return Sync(fd, [=] { return ::fsync(fd); });
}

#ifdef __APPLE__
int fcntl(int fd, int operation) {
  assert(operation == F_FULLFSYNC);
  return Sync(fd, [=] { return ::fcntl(fd, operation); });
}
#endif

}  // namespace storage

namespace paxos {

int ftruncate(int fd, off_t end) {
  return Run(Call::kTruncate, [=] { return ::ftruncate(fd, end); });
}

int renameat(int from, const char* before, int to, const char* after) {
  return Run(Call::kPublish, [=] { return ::renameat(from, before, to, after); });
}

int unlinkat(int dir, const char* name, int flags) {
  return Run(Call::kRemove, [=] { return ::unlinkat(dir, name, flags); });
}

}  // namespace paxos
}  // namespace quorumkit
