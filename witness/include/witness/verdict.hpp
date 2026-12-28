// A check covers the recorded events through the first failure.
#pragma once

#include <cstddef>

namespace witness {

enum class Status { kEmpty, kIncomplete, kViolation, kPassed };

struct Verdict {
  Status status;
  std::size_t through;  // Number of events checked, including the one that failed.

  // A pass requires at least one event and a complete recording.
  bool Passed() const noexcept { return status == Status::kPassed; }
};

}  // namespace witness
