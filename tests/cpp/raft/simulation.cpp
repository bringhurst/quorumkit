#include "quorumkit/raft/simulation.hpp"

#include <cassert>
#include <chrono>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "quorumkit/raft/timeline.h"

namespace {

using namespace std::chrono_literals;
using Group = quorumkit::raft::Simulation<std::string, std::string>;

std::string Correct(std::string& name, std::string_view command) { return std::exchange(name, std::string(command)); }

template <class Error, class Call>
void Expect(Call call) {
  try {
    call();
    assert(false);
  } catch (const Error&) {
  }
}

// The replacement leader must remember which name Alice changed. The
// front desk loses its application state and replays both corrections.
void Handoff(uint64_t seed) {
  Group registry("Dave", Correct, 3, seed);
  const auto front = registry.WaitForLeader();
  const auto alice = registry.Submit(front, "Steve");
  assert(alice.result == "Dave" && alice.position.group == front.group);
  registry.Crash(front);

  const auto next = registry.WaitForLeader();
  assert(next.id != front.id);
  assert(registry.ReadWithQuorum(next) == "Steve");
  const std::string bytes("S\0\xff", 3);
  const auto bob = registry.Submit(next, bytes);
  assert(bob.result == "Steve" && bob.position.index > alice.position.index);

  const auto reopened = registry.Restart(front);
  assert(reopened.id == front.id && reopened.generation != front.generation);
  assert(registry.ReadAtLeast(reopened, bob.position) == bytes);
  Expect<std::invalid_argument>([&] { registry.Crash(front); });
  Expect<std::invalid_argument>([&] { (void)registry.Restart(front); });
  assert(registry.ReadAtLeast(reopened, alice.position) == bytes);

  Group archive("Dave", Correct, 1, seed);
  const auto clerk = archive.WaitForLeader();
  Expect<std::invalid_argument>([&] { (void)archive.ReadAtLeast(clerk, alice.position); });
  Expect<std::invalid_argument>([&] { (void)archive.ReadWithQuorum(next); });
}

void Snapshot() {
  using Fees = quorumkit::raft::Simulation<int, int>;
  const auto collect = [](int& total, std::string_view fee) { return total += std::stoi(std::string(fee)); };
  unsigned restores = 0;
  Fees book(0, collect, 3, 42,
            {[](int total) { return std::to_string(total); },
             [&](std::string_view bytes) {
               ++restores;
               return std::stoi(std::string(bytes));
             }});
  const auto leader = book.WaitForLeader();
  const auto offline = book.GetVoter((leader.id + 1) % 3);
  book.Crash(offline);
  const auto first = book.Submit(leader, "7");
  book.SaveSnapshot(leader);
  Expect<std::invalid_argument>([&] { book.SaveSnapshot(leader); });
  const auto second = book.Submit(leader, "2");

  const auto back = book.Restart(offline);
  assert(book.ReadAtLeast(back, second.position) == 9 && restores == 1);
  book.Crash(back);
  const auto reopened = book.Restart(back);
  Expect<std::invalid_argument>([&] { book.SaveSnapshot(back); });
  assert(book.ReadAtLeast(reopened, first.position) == 7 && restores == 2);
  assert(book.ReadAtLeast(reopened, second.position) == 9);
  book.SaveSnapshot(reopened);
  book.Crash(reopened);
  assert(book.ReadAtLeast(book.Restart(reopened), first.position) == 9 && restores == 3);
}

void RejectImage() {
  Group registry("Dave", Correct, 1, 42,
                 {[](const std::string& name) { return name; },
                  [](std::string_view) -> std::string { throw std::domain_error("Cannot load the sign"); }});
  const auto leader = registry.WaitForLeader();
  (void)registry.Submit(leader, "Steve");
  registry.SaveSnapshot(leader);
  registry.Crash(leader);
  Expect<std::domain_error>([&] { (void)registry.Restart(leader); });
  Expect<std::logic_error>([&] { (void)registry.WaitForLeader(); });
}

void LateReply() {
  Group registry("Dave", Correct);
  Expect<Group::TimedOut>([&] { (void)registry.WaitForLeader(1ms); });
  const auto leader = registry.WaitForLeader();
  const auto follower = registry.GetVoter((leader.id + 1) % 3);
  Expect<Group::NotLeader>([&] { (void)registry.Submit(follower, "Shirley"); });
  Expect<std::invalid_argument>([&] { (void)registry.Submit(leader, "Steve", -1ms); });

  // The packet is still on the wire at the deadline. The next call can
  // apply both commands. Match its result by position, even on one voter.
  Expect<Group::OutcomeUnknown>([&] { (void)registry.Submit(leader, "Steve", 1ms); });
  assert(registry.PacketsInFlight() > 0);
  assert(registry.Submit(leader, "").result == "Steve");
  assert(registry.ReadWithQuorum(leader).empty());
}

void Reentry() {
  // A callback cannot borrow the next command while it still holds the
  // current one's bytes. Catching that error lets the correction finish.
  using Flag = quorumkit::raft::Simulation<bool, bool>;
  Flag registry(false, [&](bool& changed, std::string_view name) {
    Expect<std::logic_error>([&] { (void)registry.GetVoter(0); });
    assert(name == "Steve");
    return std::exchange(changed, true);
  });

  const auto leader = registry.WaitForLeader();
  assert(!registry.Submit(leader, "Steve").result);
  assert(registry.ReadWithQuorum(leader));
}

void ClockOwner() {
  quorumkit_raft_timeline* clock;
  assert(quorumkit_raft_timeline_open(0, &clock) == QUORUMKIT_RAFT_SIM_OK);
  uint64_t ticket;
  assert(quorumkit_raft_timeline_schedule(clock, 10, &ticket) == QUORUMKIT_RAFT_SIM_OK);

  // Another thread cannot take the timer or advance the owner's time.
  // Once the owner is done, a cleanup thread can free the clock.
  quorumkit_raft_event event{};
  std::thread other([&] {
    assert(quorumkit_raft_timeline_next(clock, 20, &event) == QUORUMKIT_RAFT_SIM_INVALID);
    assert(event.ticket == 0);
  });
  other.join();

  assert(quorumkit_raft_timeline_next(clock, 10, &event) == QUORUMKIT_RAFT_SIM_OK);
  assert(event.ticket == ticket && !event.dropped);
  std::thread cleanup([&] { quorumkit_raft_timeline_close(clock); });
  cleanup.join();
}

void ApplicationFailure() {
  Group registry("Dave", [](std::string&, std::string_view) -> std::string {
    throw std::domain_error("Cannot decode the correction");
  });
  const auto leader = registry.WaitForLeader();

  std::thread other([&] { Expect<std::logic_error>([&] { (void)registry.GetVoter(0); }); });
  other.join();

  Expect<std::domain_error>([&] { (void)registry.Submit(leader, "Steve"); });
  Expect<std::logic_error>([&] { (void)registry.ReadWithQuorum(leader); });
}

}  // namespace

int main() {
  for (uint64_t seed = 0; seed < 32; ++seed) {
    Handoff(seed);
  }

  Snapshot();
  RejectImage();
  LateReply();
  Reentry();
  ClockOwner();
  ApplicationFailure();
}
