#include <cassert>

#include "quorumkit/raft/replica.hpp"

int main() {
  auto replica =
      quorumkit::raft::Replica::Create({.term = 5, .voted_for = 2, .has_vote = true}, {.term = 4, .index = 8});
  assert(replica);

  auto status = replica->HearLeader(4);
  assert(status.hard_state.term == 5 && status.hard_state.has_vote);
  status = replica->HearLeader(5);
  assert(status.hard_state.has_vote && status.hard_state.voted_for == 2);
  assert(!replica->InstallSnapshot(4, {.term = 3, .index = 4}, 3));

  auto installed = replica->InstallSnapshot(4, {.term = 3, .index = 6}, 3);
  assert(installed && *installed);
  status = replica->GetStatus();
  assert(status.last_log.index == 8 && status.last_log.term == 4);
  assert(status.hard_state.term == 5 && status.hard_state.voted_for == 2);

  status = replica->HearLeader(6);
  assert(status.hard_state.term == 6 && !status.hard_state.has_vote);
  assert(!replica->InstallSnapshot(6, {.term = 7, .index = 7}, 4));
  installed = replica->InstallSnapshot(6, {.term = 5, .index = 7}, 4);
  assert(installed && !*installed);
  status = replica->GetStatus();
  assert(status.last_log.index == 7 && status.last_log.term == 5);
  assert(status.hard_state.term == 6 && !status.hard_state.has_vote);

  installed = replica->InstallSnapshot(7, {.term = 6, .index = 12}, 0);
  assert(installed && !*installed);
  status = replica->GetStatus();
  assert(status.last_log.index == 12 && status.last_log.term == 6);
}
