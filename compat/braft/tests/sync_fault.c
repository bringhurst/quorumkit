#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

// The prefix child runs one cut on one thread. Count only syncs of
// its log directory. The first publishes log_meta. Each later one
// follows the removal of exactly one segment.
static int stop_after_sync;

static int matches(int fd, const char* path) {
  struct stat target;
  struct stat current;
  return path && stat(path, &target) == 0 && fstat(fd, &current) == 0 && target.st_dev == current.st_dev &&
         target.st_ino == current.st_ino;
}

static int fail_sync(int fd) {
  // The same capacity error on the private stage and the directory
  // after rename must lead to different recovery decisions.
  if (matches(fd, getenv("QUORUMKIT_FULL_AT_SYNC"))) {
    errno = ENOSPC;
    return 1;
  }
  if (matches(fd, getenv("QUORUMKIT_FAIL_DIRECTORY_SYNC"))) {
    // The batch child renamed a full segment. Stop before the directory
    // sync so the parent can inspect the log without an orderly shutdown.
    if (getenv("QUORUMKIT_EXIT_BEFORE_DIRECTORY_SYNC")) {
      _exit(0);
    }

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

// The descriptor is gone even when the filesystem reports a delayed
// write error. A second close could hit an unrelated file.
static int close_with_fault(int fd, int (*release)(int)) {
  const int fail = matches(fd, getenv("QUORUMKIT_FAIL_PAYLOAD_CLOSE"));
  const int full = matches(fd, getenv("QUORUMKIT_FULL_AT_CLOSE"));
  const int result = release(fd);
  if ((fail || full) && result == 0) {
    errno = full ? ENOSPC : EIO;
    return -1;
  }
  return result;
}

// Return the same error with either version at the destination. This
// test observes the live names. A power cut can still change them.
static int rename_with_fault(int from, const char* source, int to, const char* target,
                             int (*publish)(int, const char*, int, const char*)) {
  if (!matches(to, getenv("QUORUMKIT_RENAME_IO_ERROR"))) {
    return publish(from, source, to, target);
  }
  if (getenv("QUORUMKIT_ERROR_AFTER_RENAME") && publish(from, source, to, target) < 0) {
    return -1;
  }
  errno = EIO;
  return -1;
}

#ifdef __APPLE__
static int sync_with_fault(int fd) { return fail_sync(fd) ? -1 : finish_sync(fsync(fd)); }
static int close_payload(int fd) { return close_with_fault(fd, close); }
static int rename_record(int from, const char* source, int to, const char* target) {
  return rename_with_fault(from, source, to, target, renameat);
}

__attribute__((used, section("__DATA,__interpose"))) static const void* const interpose[][2] = {
    {(void*)sync_with_fault, (void*)fsync},
    {(void*)close_payload, (void*)close},
    {(void*)rename_record, (void*)renameat}};
#else
int __real_fsync(int fd);
int __real_close(int fd);
int __real_renameat(int from, const char* source, int to, const char* target);

int __wrap_fsync(int fd) { return fail_sync(fd) ? -1 : finish_sync(__real_fsync(fd)); }
int __wrap_close(int fd) { return close_with_fault(fd, __real_close); }
int __wrap_renameat(int from, const char* source, int to, const char* target) {
  return rename_with_fault(from, source, to, target, __real_renameat);
}
#endif
