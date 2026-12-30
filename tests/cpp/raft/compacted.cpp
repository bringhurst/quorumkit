// Can Alice use an old commit after a simulated voter drops its prefix?
#include <cassert>

#include "schedule.hpp"

namespace quorumkit::raft::simulation {
namespace {

void ReadAcrossCut() {
  Schedule clock(1, 42);
  auto& voter = clock.voters.front();
  assert(clock.Wait(5000, [&] { return voter.View().leader_ready; }));
  const auto term = voter.View().term;
  LogPosition first{}, cut{}, next{};
  assert(!voter.driver->Submit(clock.Now(), term, "7", first));
  assert(!voter.driver->Submit(clock.Now(), term, "2", cut));
  assert(voter.Applied(first) && voter.Applied(cut));
  assert(!voter.Applied({term, 1}));  // Opening no-op.

  // The host has applied both fees. Save through the second and leave
  // only the next command in the live vector.
  assert(clock.applied.size() == 2 && clock.applied[0].command == "7" && clock.applied[1].command == "2");
  clock.applied.clear();
  assert(!voter.driver->SaveSnapshot(clock.Now(), [&](const auto& metadata) {
    assert(metadata.position.index == cut.index && metadata.position.term == cut.term);
    return SnapshotPublication{.error = {}, .published = true};
  }));
  assert(!voter.driver->Submit(clock.Now(), term, "1", next));
  assert(voter.disk.first == next.index && voter.disk.log.size() == 1);
  assert(voter.Applied(next) && voter.Matches(next, "1"));
  assert(!voter.Matches(next, "7") && !voter.Matches({term + 1, next.index}, "1"));
  assert(!voter.Matches(first, "7") && !voter.Matches(cut, "2"));
  assert(voter.Applied(first) && voter.Applied(cut));
  assert(!voter.Applied({term + 1, first.index}));
  assert(!voter.Applied({term + 1, cut.index}));
  assert(!voter.Applied({term + 1, next.index}));
  assert(!voter.Applied({term, next.index + 1}));
}

}  // namespace
}  // namespace quorumkit::raft::simulation

int main() { quorumkit::raft::simulation::ReadAcrossCut(); }
