#include <array>
#include <cassert>

#include "quorumkit/replica.hpp"

int main() {
  auto replica = quorumkit::Replica::Create({.term = 4, .voted_for = 8, .has_vote = true}, {.term = 3, .index = 6});
  assert(replica && replica->GetStatus().role == QUORUMKIT_FOLLOWER);

  constexpr std::array<uint64_t, 3> old_voters{1, 2, 5};
  constexpr std::array<uint64_t, 3> voters{1, 3, 4};
  const quorumkit::ConfigurationView joint{.voters = voters, .old_voters = old_voters};
  constexpr std::array<uint64_t, 3> duplicates{1, 1, 3};
  assert(!replica->BeginCampaign({.voters = duplicates}, 1, 10));
  assert(!replica->BeginCampaign(joint, 9, 10));
  assert(!replica->BeginCampaign(joint, 1, 4));

  auto started = replica->BeginCampaign(joint, 1, 10);
  assert(started && started->role == QUORUMKIT_CANDIDATE);
  assert(started->hard_state.term == 5 && started->hard_state.has_vote && started->hard_state.voted_for == 1);
  assert(started->last_log.index == 6 && started->last_log.term == 3);

  const auto old_grant = quorumkit::VoteReply{.peer = 2, .request_term = 5, .term = 5, .granted = true};
  assert(replica->ReceiveVoteReply(old_grant).role == QUORUMKIT_CANDIDATE);
  assert(replica->ReceiveVoteReply(old_grant).role == QUORUMKIT_CANDIDATE);
  assert(replica->ReceiveVoteReply({.peer = 3, .request_term = 4, .term = 5, .granted = true}).role ==
         QUORUMKIT_CANDIDATE);

  const auto won = replica->ReceiveVoteReply({.peer = 3, .request_term = 5, .term = 5, .granted = true});
  assert(won.role == QUORUMKIT_LEADER && won.hard_state.term == 5);
  assert(!replica->BeginCampaign(joint, 1, 10));

  const quorumkit::LogView log{.base = {.term = 3, .index = 6}, .terms = {}, .committed = 6};
  quorumkit::AppendRequest heartbeat{.term = 4, .previous = {.term = 2, .index = 6}, .terms = {}, .leader_commit = 6};
  const auto stale = replica->AppendEntries(log, heartbeat);
  assert(stale && !stale->accepted && replica->GetStatus().role == QUORUMKIT_LEADER);

  heartbeat.term = 5;
  const auto mismatched = replica->AppendEntries(log, heartbeat);
  assert(mismatched && !mismatched->accepted && replica->GetStatus().role == QUORUMKIT_FOLLOWER);
  assert(mismatched->hard_state.has_vote && mismatched->hard_state.voted_for == 1);

  started = replica->BeginCampaign(joint, 1, 10);
  assert(started && started->role == QUORUMKIT_CANDIDATE && started->hard_state.term == 6);
  const auto stranger = replica->ReceiveVoteReply({.peer = 7, .request_term = 6, .term = 9, .granted = false});
  assert(stranger.role == QUORUMKIT_CANDIDATE && stranger.hard_state.term == 6);

  const auto superseded = replica->ReceiveVoteReply({.peer = 3, .request_term = 6, .term = 7, .granted = false});
  assert(superseded.role == QUORUMKIT_FOLLOWER && superseded.hard_state.term == 7 && !superseded.hard_state.has_vote);

  constexpr std::array<uint64_t, 1> solo{1};
  started = replica->BeginCampaign({.voters = solo}, 1, 8);
  assert(started && started->role == QUORUMKIT_LEADER && started->hard_state.term == 8);
  assert(started->hard_state.has_vote && started->hard_state.voted_for == 1);
}
