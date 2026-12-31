// Three check intervals pass while the destination cannot answer.
// How many different images must the voter keep ready?
#include <cassert>
#include <stdexcept>

#include "schedule.hpp"

namespace quorumkit::backup {
namespace {

constexpr Timing kTiming{10, 25, 100, 4, 16};

void ThreeMissedChecks() {
  Schedule owner(kTiming, "registry", "west", 0, 1, true);
  owner.Observe(0, 2);
  const auto first = owner.Start(0).value();
  assert(first.minimum_index == 2 && first.deadline_ms == 25);
  owner.Observe(10, 3);
  owner.Observe(20, 4);
  assert(!owner.Expired(24) && owner.Expired(25));
  owner.Observe(30, 5);

  // Expiry leaves the outstanding attempt in charge of its resources.
  // A late callback cannot start a second job or move a new clock.
  assert(owner.Pending() && !owner.Start(30));
  assert(owner.Finish(31, first.ticket, Outcome::kTransient));
  assert(!owner.Start(32));
  const auto retry = owner.Start(35).value();
  assert(retry.minimum_index == 2 && retry.deadline_ms == 60);
  assert(!owner.Finish(UINT64_MAX, first.ticket, Outcome::kVerified, 2));
  assert(owner.Finish(36, retry.ticket, Outcome::kVerified, 2));
  assert(owner.Covered() == 2 && owner.Pending());

  const auto latest = owner.Start(36).value();
  assert(latest.minimum_index == 5 && !owner.Pending());
  try {
    owner.Finish(37, latest.ticket, Outcome::kVerified, 4);
    assert(false);
  } catch (const std::invalid_argument&) {
    assert(owner.Covered() == 2);
  }
  owner.Request(6);
  assert(owner.Finish(38, latest.ticket, Outcome::kVerified, 6));
  owner.Observe(2000, 6);
  assert(!owner.Pending() && !owner.Start(2000) && owner.Covered() == 6);

  // A restart takes coverage from the operator inventory and starts a
  // new clock. One overdue check covers every missed interval.
  Schedule reopened(kTiming, "registry", "west", 1, owner.Covered(), true);
  reopened.Observe(1, 7);
  const auto next = reopened.Start(1).value();
  assert(next.minimum_index == 7 && next.ticket != latest.ticket);
  assert(!reopened.Finish(38, latest.ticket, Outcome::kVerified, 6));
  assert(reopened.Finish(2, next.ticket, Outcome::kVerified, 7));
}

void ManualOnly() {
  Schedule owner({std::nullopt, 25, 30, 1, 2}, "fees", "west", 0, 0, true);
  owner.Observe(10, 2);
  assert(!owner.Start(10));
  owner.Request(2);
  const auto first = owner.Start(10).value();
  assert(owner.Finish(35, first.ticket, Outcome::kTransient));
  assert(!owner.Start(35));
  const auto retry = owner.Start(36).value();
  assert(retry.deadline_ms == 40);
  assert(owner.Finish(40, retry.ticket, Outcome::kTransient));
  assert(owner.Stopped() && owner.Covered() == 0 && !owner.Start(50));
}

void ClockLimits() {
  try {
    Schedule invalid({0, 25, 100, 1, 10}, "fees", "west", 0, 0, false);
    assert(false);
  } catch (const std::invalid_argument&) {
  }

  Schedule owner(kTiming, "fees", "west", UINT64_MAX - 20, 0, true);
  owner.Observe(UINT64_MAX - 20, 2);
  try {
    (void)owner.Start(UINT64_MAX - 20);
    assert(false);
  } catch (const std::overflow_error&) {
    assert(owner.Pending() && !owner.Covered());
  }
  try {
    owner.Observe(1, 3);
    assert(false);
  } catch (const std::invalid_argument&) {
    assert(!owner.Covered());
  }
}

}  // namespace
}  // namespace quorumkit::backup

int main() {
  quorumkit::backup::ThreeMissedChecks();
  quorumkit::backup::ManualOnly();
  quorumkit::backup::ClockLimits();
}
