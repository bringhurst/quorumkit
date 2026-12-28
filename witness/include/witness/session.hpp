// Record one run in memory. Replay its events in the order the caller saw them.
#pragma once

#include <cstddef>
#include <vector>

#include "witness/sink.hpp"
#include "witness/verdict.hpp"

namespace witness {

template <typename Event>
class Session {
 public:
  Session() = default;
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  // Give each observer a handle to this session. Use one thread for the run.
  Sink<Event> GetSink() & noexcept { return Sink<Event>::To(*this); }

  // Stop at the first missing event so every check sees a contiguous prefix.
  void MarkGap() noexcept { complete_ = false; }

  // Keep failures in the recorder from changing the operation under test.
  void Record(const Event& event) noexcept {
    if (!complete_) {
      return;
    }

    try {
      events_.push_back(event);
    } catch (...) {
      MarkGap();
    }
  }

  // Start each check with its own copy of the rule. Observe returns false
  // at the first event that breaks the rule.
  template <typename Rule>
  [[nodiscard]] Verdict Check(Rule rule) const {
    std::size_t through = 0;
    for (const auto& event : events_) {
      ++through;
      if (!rule.Observe(event)) {
        return {Status::kViolation, through};
      }
    }

    if (!complete_) {
      return {Status::kIncomplete, through};
    }

    return {events_.empty() ? Status::kEmpty : Status::kPassed, through};
  }

 private:
  std::vector<Event> events_;
  bool complete_ = true;
};

}  // namespace witness
