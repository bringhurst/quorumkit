// Count distinct resources in use in one pool. Start with an empty pool.
#pragma once

#include <cstddef>
#include <set>

namespace witness {

template <typename Id>
struct ResourceEvent {
  enum class Action { kAcquire, kRelease };

  Action action;
  Id id;

  // Report the ID that entered the pool.
  static ResourceEvent Acquire(const Id& id) { return {Action::kAcquire, id}; }

  // Report the ID that left the pool.
  static ResourceEvent Release(const Id& id) { return {Action::kRelease, id}; }
};

template <typename Id>
class Capacity {
 public:
  // Allow at most limit distinct IDs at any step.
  explicit Capacity(std::size_t limit) : limit_(limit) {}

  // Repeating an admission or a release leaves the count unchanged.
  bool Observe(const ResourceEvent<Id>& event) {
    if (event.action == ResourceEvent<Id>::Action::kAcquire) {
      active_.insert(event.id);
    } else {
      active_.erase(event.id);
    }

    return active_.size() <= limit_;
  }

 private:
  std::size_t limit_;
  std::set<Id> active_;
};

}  // namespace witness
