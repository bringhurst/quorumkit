#include <errno.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static int fail_sync(int fd) {
  const char* path = getenv("QUORUMKIT_FAIL_DIRECTORY_SYNC");
  struct stat target;
  struct stat current;
  if (path && stat(path, &target) == 0 && fstat(fd, &current) == 0 && target.st_dev == current.st_dev &&
      target.st_ino == current.st_ino) {
    errno = EIO;
    return 1;
  }

  return 0;
}

#ifdef __APPLE__
static int sync_with_fault(int fd) { return fail_sync(fd) ? -1 : fsync(fd); }

__attribute__((used, section("__DATA,__interpose"))) static const void* const interpose[][2] = {
    {(void*)sync_with_fault, (void*)fsync}};
#else
int __real_fsync(int fd);

int __wrap_fsync(int fd) { return fail_sync(fd) ? -1 : __real_fsync(fd); }
#endif
