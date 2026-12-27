#include <array>
#include <cassert>

#include "quorumkit/raft/replica.hpp"

// C is down. To replace C with D we need A, B and D together during
// the four-voter stage. Losing B leaves a majority on the final list.
static void ReplaceC() {
  using quorumkit::raft::ConfigurationView;

  constexpr std::array<uint64_t, 3> abc{1, 2, 3};
  constexpr std::array<uint64_t, 4> abcd{1, 2, 3, 4};
  constexpr std::array<uint64_t, 3> abd{1, 2, 4};
  const ConfigurationView adding{.voters = abcd, .old_voters = abc};
  const ConfigurationView removing{.voters = abd, .old_voters = abcd};

  assert(adding.CanLose(abd, 0) && removing.CanLose(abd, 0));
  assert(!adding.CanLose(abd, 1) && !removing.CanLose(abd, 1));
  assert(ConfigurationView{.voters = abd}.CanLose(abd, 1));
  assert(adding.CanLose(abcd, 1) && removing.CanLose(abcd, 1));
}

int main() {
  ReplaceC();

  auto replica =
      quorumkit::raft::Replica::Create({.term = 4, .voted_for = 8, .has_vote = true}, {.term = 3, .index = 6});
  assert(replica && replica->GetStatus().role == QUORUMKIT_RAFT_FOLLOWER);

  constexpr std::array<uint64_t, 3> old_voters{1, 2, 5};
  constexpr std::array<uint64_t, 3> voters{1, 3, 4};
  const quorumkit::raft::ConfigurationView joint{.voters = voters, .old_voters = old_voters};
  constexpr std::array<uint64_t, 3> duplicates{1, 1, 3};
  assert(!replica->BeginCampaign({.voters = duplicates}, 1, 10));
  assert(!replica->BeginCampaign(joint, 9, 10));
  assert(!replica->BeginCampaign(joint, 1, 4));

  auto started = replica->BeginCampaign(joint, 1, 10);
  assert(started && started->role == QUORUMKIT_RAFT_CANDIDATE);
  assert(started->hard_state.term == 5 && started->hard_state.has_vote && started->hard_state.voted_for == 1);
  assert(started->last_log.index == 6 && started->last_log.term == 3);

  const auto old_grant = quorumkit::raft::VoteReply{.peer = 2, .request_term = 5, .term = 5, .granted = true};
  assert(replica->ReceiveVoteReply(old_grant).role == QUORUMKIT_RAFT_CANDIDATE);
  assert(replica->ReceiveVoteReply(old_grant).role == QUORUMKIT_RAFT_CANDIDATE);
  assert(replica->ReceiveVoteReply({.peer = 3, .request_term = 4, .term = 5, .granted = true}).role ==
         QUORUMKIT_RAFT_CANDIDATE);

  const auto won = replica->ReceiveVoteReply({.peer = 3, .request_term = 5, .term = 5, .granted = true});
  assert(won.role == QUORUMKIT_RAFT_LEADER && won.hard_state.term == 5);
  assert(!replica->BeginCampaign(joint, 1, 10));

  constexpr std::array<uint64_t, 4> old_contacts{1, 2, 2, 7};
  constexpr std::array<uint64_t, 5> joint_contacts{1, 2, 3, 3, 7};
  const auto& elected = *replica;
  assert(!elected.HasLeaderQuorum({}) && !elected.HasLeaderQuorum(old_contacts));
  assert(elected.HasLeaderQuorum(joint_contacts));
  const auto queried = elected.GetStatus();
  assert(queried.role == QUORUMKIT_RAFT_LEADER && queried.hard_state.term == 5 && queried.hard_state.voted_for == 1);
  assert(replica->CheckLeaderQuorum(joint_contacts)->role == QUORUMKIT_RAFT_LEADER);

  const quorumkit::raft::LogView log{.base = {.term = 3, .index = 6}, .terms = {}, .committed = 6};
  quorumkit::raft::AppendRequest heartbeat{
      .term = 4, .previous = {.term = 2, .index = 6}, .terms = {}, .leader_commit = 6};
  const auto stale = replica->AppendEntries(log, heartbeat);
  assert(stale && !stale->accepted && replica->GetStatus().role == QUORUMKIT_RAFT_LEADER);

  heartbeat.term = 5;
  const auto mismatched = replica->AppendEntries(log, heartbeat);
  assert(mismatched && !mismatched->accepted && replica->GetStatus().role == QUORUMKIT_RAFT_FOLLOWER);
  assert(mismatched->hard_state.has_vote && mismatched->hard_state.voted_for == 1);
  assert(!elected.HasLeaderQuorum(joint_contacts));

  started = replica->BeginCampaign(joint, 1, 10);
  assert(started && started->role == QUORUMKIT_RAFT_CANDIDATE && started->hard_state.term == 6);
  const auto stranger = replica->ReceiveVoteReply({.peer = 7, .request_term = 6, .term = 9, .granted = false});
  assert(stranger.role == QUORUMKIT_RAFT_CANDIDATE && stranger.hard_state.term == 6);

  const auto superseded = replica->ReceiveVoteReply({.peer = 3, .request_term = 6, .term = 7, .granted = false});
  assert(superseded.role == QUORUMKIT_RAFT_FOLLOWER && superseded.hard_state.term == 7 &&
         !superseded.hard_state.has_vote);

  constexpr std::array<uint64_t, 1> solo{1};
  started = replica->BeginCampaign({.voters = solo}, 1, 8);
  assert(started && started->role == QUORUMKIT_RAFT_LEADER && started->hard_state.term == 8);
  assert(started->hard_state.has_vote && started->hard_state.voted_for == 1);

  auto replica_with_suffix = quorumkit::raft::Replica::Create({}, {});
  assert(replica_with_suffix);
  auto& leader = *replica_with_suffix;
  constexpr std::array<uint64_t, 1> previous_terms{1};
  assert(!leader.AppendLocal(10));
  const auto appended = leader.AppendEntries({.base = {}, .terms = {}, .committed = 0},
                                             {.term = 1, .previous = {}, .terms = previous_terms, .leader_commit = 0});
  assert(appended && appended->accepted);

  assert(leader.BeginCampaign(joint, 1, 10));
  assert(leader.ReceiveVoteReply({.peer = 2, .request_term = 2, .term = 2, .granted = true}).role ==
         QUORUMKIT_RAFT_CANDIDATE);
  assert(leader.ReceiveVoteReply({.peer = 3, .request_term = 2, .term = 2, .granted = true}).role ==
         QUORUMKIT_RAFT_LEADER);
  constexpr std::array<quorumkit::raft::Match, 3> matched_through_one{{{1, 1}, {2, 1}, {3, 1}}};
  assert(leader.LeaderCommit({}, previous_terms, matched_through_one) == 0);

  const auto position = leader.AppendLocal(2);
  assert(position && position->term == 2 && position->index == 2);
  assert(!leader.AppendLocal(2));
  constexpr std::array<uint64_t, 2> terms{1, 2};
  constexpr std::array<quorumkit::raft::Match, 3> old_majority{{{1, 2}, {2, 2}, {3, 1}}};
  constexpr std::array<quorumkit::raft::Match, 3> both_majorities{{{1, 2}, {2, 2}, {3, 2}}};
  constexpr std::array<quorumkit::raft::Match, 2> beyond_last{{{1, 3}, {2, 3}}};
  assert(!leader.LeaderCommit({}, terms, beyond_last));
  assert(leader.LeaderCommit({}, terms, old_majority) == 0);
  assert(leader.LeaderCommit({}, terms, both_majorities) == 2);

  const auto stepped_down = leader.RequestVote({.term = 3, .candidate = 2, .last_log = *position});
  assert(stepped_down.granted && leader.GetStatus().role == QUORUMKIT_RAFT_FOLLOWER);
  assert(!leader.AppendLocal(10));
  assert(leader.LeaderCommit({}, terms, both_majorities) == 0);

  auto pre_voter = quorumkit::raft::Replica::Create({.term = 4, .voted_for = 8, .has_vote = true}, {});
  assert(pre_voter);
  auto pre = pre_voter->BeginPreCampaign(joint, 1, 10, 10);
  assert(pre && pre->pre_vote_term == 5 && pre->pre_vote_round == 10);
  assert(pre->role == QUORUMKIT_RAFT_FOLLOWER && pre->hard_state.term == 4 && pre->hard_state.voted_for == 8);

  pre = pre_voter->BeginPreCampaign(joint, 1, 10, 11);
  assert(pre && pre->pre_vote_term == 5 && pre->pre_vote_round == 11);
  const quorumkit::raft::VoteReply pre_grant{.peer = 2, .request_term = 5, .term = 4, .granted = true};
  assert(pre_voter->ReceivePreVoteReply(10, pre_grant).hard_state.term == 4);
  const quorumkit::raft::VoteReply new_pre_grant{.peer = 3, .request_term = 5, .term = 3, .granted = true};
  assert(pre_voter->ReceivePreVoteReply(11, new_pre_grant).hard_state.term == 4);
  const auto election = pre_voter->ReceivePreVoteReply(11, pre_grant);
  assert(election.role == QUORUMKIT_RAFT_CANDIDATE && election.pre_vote_term == 0);
  assert(election.hard_state.term == 5 && election.hard_state.voted_for == 1);

  pre = pre_voter->BeginPreCampaign(joint, 1, 10, 12);
  assert(pre && pre->pre_vote_term == 6);
  const auto heard_leader = pre_voter->AppendEntries({.base = {}, .terms = {}, .committed = 0},
                                                     {.term = 5, .previous = {}, .terms = {}, .leader_commit = 0});
  assert(heard_leader && heard_leader->accepted && pre_voter->GetStatus().pre_vote_term == 0);
  const quorumkit::raft::VoteReply ahead{.peer = 2, .request_term = 6, .term = 7, .granted = false};
  assert(pre_voter->ReceivePreVoteReply(12, ahead).hard_state.term == 5);
  assert(pre_voter->BeginPreCampaign(joint, 1, 10, 13));
  const auto higher = pre_voter->ReceivePreVoteReply(13, ahead);
  assert(higher.hard_state.term == 7 && !higher.hard_state.has_vote && higher.pre_vote_term == 0);

  auto member = quorumkit::raft::Replica::Create({}, {});
  assert(member && member->BeginCampaign({.voters = solo}, 1, 10));
  assert(!member->AppendMembership(0, 10));
  constexpr std::array<uint64_t, 1> replacement{2};
  constexpr std::array<quorumkit::raft::Match, 1> empty_match{{{2, 0}}};
  assert(!member->MembershipCaughtUp(replacement, {}));
  assert(member->MembershipCaughtUp(replacement, empty_match));

  assert(member->AppendLocal(10));
  constexpr std::array<quorumkit::raft::Match, 1> ready_match{{{2, 1}}};
  assert(member->MembershipCaughtUp(solo, {}));
  assert(!member->MembershipCaughtUp(replacement, empty_match));
  assert(member->MembershipCaughtUp(replacement, ready_match));
  assert(member->MembershipCaughtUpThrough(0, replacement, empty_match));
  assert(!member->MembershipCaughtUpThrough(0, replacement, {}));
  assert(!member->MembershipCaughtUpThrough(1, replacement, empty_match));
  assert(!member->MembershipCaughtUpThrough(2, replacement, ready_match));
  assert(!member->AppendMembership(0, 10, replacement));
  assert(member->AppendMembership(1, 10, replacement)->index == 2);
  assert(!member->MembershipCaughtUp(replacement, ready_match));
  assert(!member->AppendMembership(1, 10));

  constexpr std::array<uint64_t, 1> membership_term{1};
  constexpr std::array<quorumkit::raft::Match, 1> old_match{{{1, 2}}};
  constexpr std::array<quorumkit::raft::Match, 2> joint_matches{{{1, 2}, {2, 2}}};
  assert(member->LeaderCommit({.term = 1, .index = 1}, membership_term, old_match) == 1);
  assert(member->LeaderCommit({.term = 1, .index = 1}, membership_term, joint_matches) == 2);
  assert(member->MembershipCommitted(2).role == QUORUMKIT_RAFT_LEADER);
  assert(member->AppendMembership(2, 10)->index == 3);
  assert(member->MembershipCommitted(2).role == QUORUMKIT_RAFT_LEADER);

  constexpr std::array<quorumkit::raft::Match, 1> replacement_match{{{2, 3}}};
  assert(member->LeaderCommit({.term = 1, .index = 2}, membership_term, replacement_match) == 3);
  const auto removed = member->MembershipCommitted(3);
  assert(removed.role == QUORUMKIT_RAFT_FOLLOWER && removed.hard_state.term == 1 && removed.hard_state.voted_for == 1);
}
