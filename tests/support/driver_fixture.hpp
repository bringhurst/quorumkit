#ifndef QUORUMKIT_TESTS_DRIVER_FIXTURE_HPP
#define QUORUMKIT_TESTS_DRIVER_FIXTURE_HPP

#include <cassert>
#include <utility>

#include "memory_storage.hpp"
#include "quorumkit/raft/driver.hpp"

namespace quorumkit::raft::test {

inline constexpr DriverOptions kTiming{.election_timeout_ms = 40, .election_jitter_ms = 0, .heartbeat_ms = 10};

inline ReplicaConfig Config(std::vector<std::string> peers = {"a", "b"}) {
  return {.group_id = "g", .local_peer = "a", .initial_voters = {.peers = std::move(peers), .old_peers = {}}};
}

inline MembershipView InitialVoters(std::vector<std::string> peers = {"a", "b"}) {
  MembershipView view;
  view.group = "g";
  view.term = 1;
  view.voters.peers = std::move(peers);
  return view;
}

inline void ElectWithFollower(Driver& leader, Driver& follower, TimeMs now) {
  assert(!leader.Tick(now));

  for (const bool pre_vote : {true, false}) {
    const auto election = leader.TakeRequests();
    assert(election.size() == 1);

    protocol::VoteResponse vote;
    assert(!follower.ReceiveVote(now, std::get<protocol::VoteRequest>(election.front().request), pre_vote, vote));
    assert(vote.granted);

    const Reply reply = vote;
    assert(!leader.Complete(now, election.front().token, &reply));
  }
}

// Keep the call alive until the follower finishes borrowing the entries.
inline protocol::AppendResponse ReceiveBatch(Driver& follower, const OutboundRequest& call, TimeMs receive) {
  const auto& append = std::get<protocol::AppendRequest>(call.request);
  std::vector<LogEntryView> views;
  for (const auto& entry : append.entries) {
    views.push_back({.term = entry.term,
                     .kind = entry.kind,
                     .data = entry.data,
                     .voters = entry.voters.peers,
                     .old_voters = entry.voters.old_peers});
  }

  protocol::AppendResponse response;
  assert(!follower.ReceiveAppend(receive, append.header, views, response));
  return response;
}

inline void ReplicateToFollower(Driver& leader, Driver& follower, TimeMs receive, TimeMs complete) {
  const auto requests = leader.TakeRequests();
  assert(requests.size() == 1);
  const auto response = ReceiveBatch(follower, requests.front(), receive);
  assert(response.success);

  const Reply reply = response;
  assert(!leader.Complete(complete, requests.front().token, &reply));
}

}  // namespace quorumkit::raft::test

#endif
