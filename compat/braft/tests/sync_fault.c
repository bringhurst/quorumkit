#include <errno.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

// The prefix child runs one cut on one thread. Count only syncs of
// its log directory. The first publishes log_meta. Each later one
// follows the removal of exactly one segment.
static int stop_after_sync;

static int fail_sync(int fd) {
  const char* path = getenv("QUORUMKIT_FAIL_DIRECTORY_SYNC");
  struct stat target;
  struct stat current;
  if (path && stat(path, &target) == 0 && fstat(fd, &current) == 0 && target.st_dev == current.st_dev &&
      target.st_ino == current.st_ino) {
    const char* cut = getenv("QUORUMKIT_PREFIX_SYNC");
    if (cut) {
      static unsigned number;
      if (++number != strtoul(cut, NULL, 10)) {
        return 0;
      }
      if (getenv("QUORUMKIT_AFTER_SYNC")) {
        stop_after_sync = 1;
        return 0;
      }
      _exit(0);
    }

    errno = EIO;
    return 1;
  }

  return 0;
}

static int finish_sync(int result) {
  if (stop_after_sync && result == 0) {
    _exit(0);
  }
  return result;
}

#ifdef __APPLE__
static int sync_with_fault(int fd) { return fail_sync(fd) ? -1 : finish_sync(fsync(fd)); }

__attribute__((used, section("__DATA,__interpose"))) static const void* const interpose[][2] = {
    {(void*)sync_with_fault, (void*)fsync}};
#else
int __real_fsync(int fd);

int __wrap_fsync(int fd) { return fail_sync(fd) ? -1 : finish_sync(__real_fsync(fd)); }
#endif
