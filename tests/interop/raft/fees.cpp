// Can a reply on the wire make the restarted front desk count a fee twice?
#include <cassert>
#include <chrono>
#include <iostream>
#include <string_view>

#include "quorumkit/raft/simulation.hpp"

namespace {

using namespace std::chrono_literals;
using Group = quorumkit::raft::Simulation<unsigned, unsigned>;

unsigned Collect(unsigned& total, std::string_view bytes) {
  assert(bytes.size() == 8 && bytes.substr(0, 7) == std::string_view("\0\0\0\0\0\0\0", 7));
  const unsigned fee = bytes.back();
  std::cout << "apply " << total << ' ' << fee << '\n';
  total += fee;
  return total;
}

Group::Position Pay(Group& group, Group::Voter leader, char fee) {
  const char bytes[8] = {0, 0, 0, 0, 0, 0, 0, fee};
  const auto [at, total] = group.Submit(leader, {bytes, sizeof(bytes)});
  std::cout << "paid " << leader.id << ' ' << at.term << ' ' << at.index << ' ' << total << '\n';
  return at;
}

void WaitForCopies(Group& group, Group::Position at, uint64_t offline = UINT64_MAX) {
  // Read each voter in turn. Each call may first apply a command on another voter.
  for (uint64_t id = 0; id < 3; ++id) {
    if (id == offline) continue;

    const auto total = group.ReadAtLeast(group.GetVoter(id), at);
    std::cout << "seen " << id << ' ' << total << '\n';
  }
}

}  // namespace

int main() {
  Group group(0, Collect, 3, 42);
  try {
    (void)group.WaitForLeader(1ms);
    return 1;
  } catch (const Group::TimedOut&) {
    std::cout << "leader timeout\n";
  }

  const auto front = group.WaitForLeader();
  WaitForCopies(group, Pay(group, front, 3));
  try {
    (void)group.ReadWithQuorum(front, 1ms);
    return 1;
  } catch (const Group::TimedOut&) {
    std::cout << "read timeout\n";
  }

  const auto packets = group.PacketsInFlight();
  group.Crash(front);
  assert(packets > 0 && packets == group.PacketsInFlight());
  std::cout << "crash " << front.id << " in flight " << packets << '\n';

  const auto next = group.WaitForLeader();
  const auto balance = group.ReadWithQuorum(next);
  std::cout << "read " << next.id << ' ' << balance << '\n';
  const auto bob = Pay(group, next, 2);
  WaitForCopies(group, bob, front.id);

  const auto back = group.Restart(front);
  const auto restored = group.ReadAtLeast(back, bob);
  std::cout << "restart " << back.id << ' ' << restored << '\n';
}
