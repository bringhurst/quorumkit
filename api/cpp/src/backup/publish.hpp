// A name may already hold a published voter or an immutable archive
// object. Make the absence check part of the rename on this volume.
#pragma once

#include <fcntl.h>
#include <stdio.h>

#include <cerrno>

namespace quorumkit::backup::detail {

inline int PublishNew(int directory, const char* from, const char* to) {
#ifdef __APPLE__
  return renameatx_np(directory, from, directory, to, RENAME_EXCL);
#elif defined(__linux__)
  return renameat2(directory, from, directory, to, RENAME_NOREPLACE);
#else
  errno = ENOTSUP;
  return -1;
#endif
}

}  // namespace quorumkit::backup::detail
