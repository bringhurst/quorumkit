#pragma once

#include <cstddef>

namespace quorumkit::test {

// What did the voter actually write? Count bytes accepted by the kernel
// and the ones covered by a successful file sync. Keep directory syncs
// separate. A test can cut power on either side of any of these calls.
enum class Call { kRemove, kTruncate, kAppend, kWrite, kFileSync, kPublish, kDirectorySync };
enum class Fault { kNone, kFail, kShort, kInterrupt, kZero };

struct Watch {
  Fault (*before)(Call) = nullptr;
  void (*after)(Call) = nullptr;

  size_t read = 0;
  size_t written = 0;
  size_t synced = 0;
  size_t file_syncs = 0;
  size_t directory_syncs = 0;
  int pending = -1;
};

inline thread_local Watch watch;

}  // namespace quorumkit::test
