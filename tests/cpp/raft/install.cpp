// B misses a fee of 7 and its log entry goes away. Can B recover the
// receipt, apply the next fee once and help commit the following write?
#include <cassert>
#include <map>
#include <string>

#include "desk.hpp"

namespace quorumkit::raft::simulation {
namespace {

using Progress = Schedule::Progress;
using Phase = Update::Phase;
enum class Stop { kValidate, kActivate, kApply, kNone };

struct Book {
  unsigned total = 0;
  std::map<unsigned, unsigned> receipts;

  unsigned Charge(unsigned request, unsigned amount) {
    const auto [saved, fresh] = receipts.emplace(request, total + amount);
    if (fresh) {
      total = saved->second;
    }
    return saved->second;
  }
};

size_t Elect(Desk& clock) {
  size_t leader = 0;
  assert(clock.Wait(5000, [&] {
    for (leader = 0; leader < clock.voters.size(); ++leader) {
      if (clock.voters[leader].View().leader_ready) {
        return true;
      }
    }
    return false;
  }));
  return leader;
}

LogPosition Submit(Desk& clock, size_t leader, std::string_view command) {
  auto& voter = clock.voters[leader];
  LogPosition position;
  assert(!voter.driver->Submit(clock.Now(), voter.View().term, command, position));
  clock.Send(leader);
  assert(clock.Wait(5000, [&] { return voter.Applied(position); }));
  assert(voter.Matches(position, command));
  assert(!clock.applied.empty());
  clock.applied.clear();
  return position;
}

// Reading a suspended operation repeatedly cannot release the reply.
void Pending(Desk& clock, TimeMs deadline, size_t peer, Phase phase) {
  assert(clock.Until(deadline, [] { return false; }) == Progress::kNeedsHost);
  const auto ticket = clock.Pending()->ticket;
  assert(ticket.phase == phase && ticket.peer == peer);
  const auto now = clock.Now();
  const auto packets = clock.InFlight();
  assert(clock.Until(deadline, [] { return true; }) == Progress::kNeedsHost);
  assert(clock.Now() == now && clock.InFlight() == packets && clock.Pending()->ticket == ticket);
}

Book Install(Desk& clock, size_t peer, TimeMs deadline, LogPosition fee, Stop stop) {
  auto& voter = clock.voters[peer];
  Pending(clock, deadline, peer, Phase::kValidate);
  const auto offer = *clock.Pending();
  assert(offer.image->metadata.position.index == fee.index && offer.image->metadata.position.term == fee.term);
  assert(offer.image->state == "7/41:7");
  assert(!voter.published && voter.disk.first == 1);
  if (stop == Stop::kValidate) {
    // A crash discards the stage. A must learn that the call ended and
    // send another copy before B has anything to activate.
    clock.Crash(peer);
    clock.Start(peer);
    assert(!clock.Pending() && !voter.published && voter.disk.first == 1);
    Pending(clock, deadline, peer, Phase::kValidate);
    assert(!clock.Finish(offer.ticket));
  }

  const auto validate = clock.Pending()->ticket;
  const auto packets = clock.InFlight();
  assert(clock.Finish(validate) && !clock.Finish(validate));
  Pending(clock, deadline, peer, Phase::kActivate);
  assert(clock.InFlight() == packets && voter.disk.first == fee.index + 1);
  assert(voter.published && voter.published->state == offer.image->state);
  if (stop == Stop::kActivate) {
    // Publication survived. A retry covers the same cut after reopen.
    // The old activation cannot acknowledge the new owner's work.
    const auto old = clock.Pending()->ticket;
    clock.Crash(peer);
    clock.Start(peer);
    Pending(clock, deadline, peer, Phase::kValidate);
    assert(clock.Finish(clock.Pending()->ticket));
    Pending(clock, deadline, peer, Phase::kActivate);
    assert(!clock.Finish(old));
  }

  assert(clock.Pending()->image->state == "7/41:7");
  Book book{7, {{41, 7}}};
  const auto activate = clock.Pending()->ticket;
  assert(clock.Finish(activate) && !clock.Finish(activate));
  assert(!clock.Pending() && voter.Applied(fee));
  assert(clock.InFlight() == packets + (stop == Stop::kActivate ? 0 : 1));
  return book;
}

void TwoCuts(uint64_t seed) {
  Desk clock(3, seed);
  const auto leader = Elect(clock);
  const auto peer = (leader + 1) % 3;
  clock.Crash(peer);
  const auto first = Submit(clock, leader, "41:7");
  assert(!clock.Save(leader, "7/41:7"));
  const auto second = Submit(clock, leader, "42:2");

  // Miss one whole exchange while B is offline. Wait for the next
  // send, then replace A's image before the packet reaches B.
  const auto sending = [&] {
    for (const auto& progress : clock.voters[leader].View().replication) {
      if (progress.peer == std::to_string(peer)) {
        return progress.installing_snapshot;
      }
    }
    return false;
  };
  assert(clock.Wait(5000, sending));
  assert(clock.Wait(5000, [&] { return !sending(); }));
  assert(clock.Wait(5000, sending));
  clock.applied.clear();
  assert(!clock.Save(leader, "9/41:7/42:9"));
  clock.Start(peer);

  const auto deadline = clock.Now() + 5000;
  Pending(clock, deadline, peer, Phase::kValidate);
  const auto old = clock.Pending()->ticket;
  assert(clock.Pending()->image->state == "7/41:7");
  assert(clock.Finish(old));
  const auto activated = clock.Pending()->ticket;
  assert(clock.Finish(activated) && clock.voters[peer].Applied(first));

  Pending(clock, deadline, peer, Phase::kValidate);
  const auto current = clock.Pending()->ticket;
  assert(current.generation == old.generation && current.operation != old.operation);
  assert(!clock.Finish(old) && clock.Pending()->image->state == "9/41:7/42:9");
  assert(clock.Finish(current) && !clock.Finish(activated));
  assert(clock.Finish(clock.Pending()->ticket) && clock.voters[peer].Applied(second));
  assert(clock.voters[peer].disk.first == second.index + 1);
}

Book CrashDuringReplay(Desk& clock, size_t peer, TimeMs end, LogPosition second) {
  // Stop at B's first suffix callback. No acknowledgment can travel
  // while B is still deciding whether it can apply this command.
  for (;;) {
    assert(clock.Schedule::Until(end, [] { return false; }) == Progress::kNeedsHost);
    const auto ticket = clock.Pending()->ticket;
    assert(ticket.phase == Phase::kApply);
    if (ticket.peer == peer) break;
    assert(clock.Finish(ticket));
  }

  const auto stale = clock.Pending()->ticket;
  assert(clock.Pending()->position.index == second.index && clock.Pending()->command == "42:2");
  const auto packets = clock.InFlight();
  assert(clock.Save(peer, "7/41:7") == std::errc::operation_in_progress);
  clock.Crash(peer);
  assert(clock.InFlight() == packets && !clock.Finish(stale));

  clock.Start(peer);
  Pending(clock, end, peer, Phase::kValidate);
  assert(clock.Pending()->image->state == "7/41:7");
  assert(clock.Finish(clock.Pending()->ticket));
  Pending(clock, end, peer, Phase::kActivate);
  assert(clock.Finish(clock.Pending()->ticket));
  assert(!clock.Finish(stale));
  return Book{7, {{41, 7}}};
}

void CatchUp(uint64_t seed, Stop stop) {
  Desk clock(3, seed);
  const auto leader = Elect(clock);
  const auto peer = (leader + 1) % 3;
  const auto other = (leader + 2) % 3;
  clock.Crash(peer);
  const auto fee = Submit(clock, leader, "41:7");
  assert(!clock.Save(leader, "7/41:7"));
  const auto next = Submit(clock, leader, "42:2");
  assert(fee.index == 2 && next.index == 3);

  // The same read waits across both callbacks and any retries.
  clock.Start(peer);
  const auto deadline = clock.Now() + 5000;
  auto book = Install(clock, peer, deadline, fee, stop);
  if (stop == Stop::kApply) {
    book = CrashDuringReplay(clock, peer, deadline, next);
  }

  auto& voter = clock.voters[peer];
  assert(clock.Until(deadline, [&] { return voter.Applied(next); }) == Progress::kReady);
  unsigned count = 0;
  for (const auto& entry : clock.applied) {
    if (entry.ticket.peer == peer) {
      assert(entry.position.index == next.index && entry.position.term == next.term && entry.command == "42:2");
      assert(book.Charge(42, 2) == 9);
      ++count;
    }
  }
  assert(count == 1 && book.Charge(41, 7) == 7 && book.total == 9);
  clock.applied.clear();

  clock.Crash(other);
  const auto last = Submit(clock, leader, "43:1");
  assert(clock.Wait(5000, [&] { return voter.Matches(last, "43:1"); }));
}

}  // namespace
}  // namespace quorumkit::raft::simulation

int main() {
  using namespace quorumkit::raft::simulation;
  for (uint64_t seed : {1, 2, 7, 42, 1042}) {
    CatchUp(seed, Stop::kNone);
    CatchUp(seed, Stop::kValidate);
    CatchUp(seed, Stop::kActivate);
    CatchUp(seed, Stop::kApply);
    TwoCuts(seed);
  }
}
