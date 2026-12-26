#pragma once

#include <sys/types.h>

// Only journal.cpp sees these declarations before looking up its POSIX
// calls. Each test call runs the real operation unless the test stops it.
namespace quorumkit::storage {

ssize_t pread(int fd, void* data, size_t size, off_t offset);
ssize_t write(int fd, const void* data, size_t size);
ssize_t pwrite(int fd, const void* data, size_t size, off_t offset);
int fsync(int fd);
#ifdef __APPLE__
int fcntl(int fd, int operation);
#endif

}  // namespace quorumkit::storage

namespace quorumkit::paxos {

int ftruncate(int fd, off_t end);
int renameat(int from, const char* before, int to, const char* after);
int unlinkat(int dir, const char* name, int flags);

}  // namespace quorumkit::paxos
