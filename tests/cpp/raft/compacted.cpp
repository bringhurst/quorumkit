// Can Alice use an old commit after a simulated voter drops its prefix?
#include <cassert>

#include "desk.hpp"

namespace quorumkit::raft::simulation {
namespace {

void ReadAcrossCut() {
  Desk clock(1, 42);
  auto& voter = clock.voters.front();
  assert(clock.Wait(5000, [&] { return voter.View().leader_ready; }));
  const auto term = voter.View().term;
  LogPosition first{}, cut{}, next{};
  assert(!voter.driver->Submit(clock.Now(), term, "7", first));
  assert(clock.Wait(1, [&] { return voter.Applied(first); }));
  assert(!voter.driver->Submit(clock.Now(), term, "2", cut));
  assert(clock.Wait(1, [&] { return voter.Applied(cut); }));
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
  assert(clock.Wait(1, [&] { return voter.Applied(next); }));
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

// A crash at either callback leaves the same image for the next open.
// Discard private application state when the owner dies.
std::string Reopen(Desk& clock, LogPosition cut) {
  auto& voter = clock.voters.front();
  const auto now = clock.Now();
  clock.Start(0);
  const auto old = clock.Pending()->ticket;
  assert(old.phase == Update::Phase::kValidate && !voter.driver);
  const auto first = voter.disk.first;
  clock.Crash(0);
  assert(!clock.Pending() && voter.disk.first == first);

  clock.Start(0);
  assert(!clock.Finish(old));
  const auto validate = clock.Pending()->ticket;
  auto foreign = validate;
  ++foreign.group;
  assert(!clock.Finish(foreign));
  assert(clock.Finish(validate) && !clock.Finish(validate));
  assert(voter.disk.first == cut.index + 1);
  const auto interrupted = clock.Pending()->ticket;
  assert(interrupted.phase == Update::Phase::kActivate);
  assert(clock.Save(0, "unavailable") == std::errc::operation_in_progress);
  clock.Crash(0);

  clock.Start(0);
  const auto candidate = *clock.Pending();
  assert(candidate.image->metadata.position.index == cut.index);
  assert(candidate.image->metadata.position.term == cut.term);
  auto state = candidate.image->state;
  assert(clock.Finish(candidate.ticket));
  assert(!clock.Finish(interrupted));
  const auto activate = clock.Pending()->ticket;
  assert(activate.phase == Update::Phase::kActivate);
  assert(clock.Finish(activate) && !clock.Finish(activate));
  assert(clock.Now() == now && !clock.Pending() && clock.applied.empty());
  assert(voter.Applied(cut));
  return state;
}

enum class PowerCut { kBeforePublication, kAfterPublication, kNone };

void SaveAndStop(Schedule& clock, PowerCut fault) {
  auto& voter = clock.voters.front();
  const std::string state = "9/41:7/42:9";
  if (fault == PowerCut::kNone) {
    assert(!clock.Save(0, state));
    assert(voter.disk.first == 4);
  } else {
    // Fail the store call on either side of publication. Close the
    // owner only after the driver has returned from the callback.
    const auto error = voter.driver->SaveSnapshot(clock.Now(), [&](const SnapshotMetadata& metadata) {
      auto stage = std::make_shared<const Image>(Image{metadata, state});
      const bool publish = fault == PowerCut::kAfterPublication;
      if (publish) {
        voter.published = std::move(stage);
      }

      return SnapshotPublication{.error = std::make_error_code(std::errc::io_error), .published = publish};
    });
    assert(error == std::errc::io_error && voter.disk.first == 3);
  }

  clock.Crash(0);
}

void InterruptSave(PowerCut fault) {
  Desk clock(1, 42);
  auto& voter = clock.voters.front();
  assert(clock.Wait(5000, [&] { return voter.View().leader_ready; }));
  const auto term = voter.View().term;
  LogPosition first{}, second{};
  assert(!voter.driver->Submit(clock.Now(), term, "41:7", first));
  assert(clock.Save(0, "empty") == std::errc::operation_in_progress);
  assert(clock.Wait(1, [&] { return voter.Applied(first); }));
  assert(!voter.published && clock.applied.size() == 1 && clock.applied.front().command == "41:7");
  clock.applied.clear();
  assert(!clock.Save(0, "7/41:7"));
  assert(first.index == 2 && voter.disk.first == 3 && voter.disk.log.empty());

  assert(!voter.driver->Submit(clock.Now(), term, "42:2", second));
  assert(clock.Wait(1, [&] { return voter.Applied(second); }));
  assert(clock.applied.size() == 1 && clock.applied.front().command == "42:2");
  clock.applied.clear();
  SaveAndStop(clock, fault);

  // After publication the second fee belongs to the image even if
  // the first index still points at its command. Never replay it twice.
  const bool replay = fault == PowerCut::kBeforePublication;
  auto state = Reopen(clock, replay ? first : second);
  assert(state == (replay ? "7/41:7" : "9/41:7/42:9"));
  assert(voter.Applied(first) && voter.Applied(second) == !replay);
  assert(clock.Wait(5000, [&] { return voter.View().leader_ready; }));
  assert(voter.Applied(second));
  assert(clock.applied.size() == (replay ? 1 : 0));
  if (replay) {
    const auto& entry = clock.applied.front();
    assert(entry.ticket.peer == 0 && entry.position.index == second.index && entry.position.term == second.term);
    assert(entry.command == "42:2");
    clock.applied.clear();
  }
}

}  // namespace
}  // namespace quorumkit::raft::simulation

int main() {
  using namespace quorumkit::raft::simulation;
  ReadAcrossCut();
  InterruptSave(PowerCut::kBeforePublication);
  InterruptSave(PowerCut::kAfterPublication);
  InterruptSave(PowerCut::kNone);
}
