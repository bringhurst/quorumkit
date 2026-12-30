#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <utility>

namespace quorumkit::simulation {

// If two packets arrive at the same millisecond, which one runs first?
// A multimap keeps equal keys in insertion order. A callback that posts
// more work for this instant goes behind everything already waiting.
template <typename Event>
class Clock {
  using Queue = std::multimap<uint64_t, Event>;

 public:
  using Pending = typename Queue::const_iterator;

  explicit Clock(uint64_t start = 0) : now_(start) {}

  uint64_t Now() const { return now_; }
  bool Empty() const { return queue_.empty(); }
  bool Ready() const { return !Empty() && queue_.begin()->first == now_; }

  // Only the owner keeps this handle. It expires on cancellation or delivery.
  Pending Schedule(uint64_t at, Event event) { return queue_.emplace(std::max(at, now_), std::move(event)); }
  void Cancel(Pending event) { queue_.erase(event); }

  // Stop for the next event, including one exactly at the deadline.
  // Leave it queued so the driver can run its own due timers first.
  bool Advance(uint64_t deadline) {
    if (deadline < now_) throw std::logic_error("Simulation time went backwards");

    if (Empty() || queue_.begin()->first > deadline) {
      now_ = deadline;
      return false;
    }

    now_ = queue_.begin()->first;
    return true;
  }

  Event Take() {
    if (!Ready()) throw std::logic_error("No simulation event due");

    auto first = queue_.extract(queue_.begin());
    return std::move(first.mapped());
  }

  template <typename Predicate>
  uint64_t Count(Predicate matches) const {
    return std::ranges::count_if(queue_, [&](const auto& item) { return matches(item.second); });
  }

 private:
  uint64_t now_;
  Queue queue_;
};

}  // namespace quorumkit::simulation
