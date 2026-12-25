#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "quorumkit/paxos/ring.h"
#include "quorumkit/paxos/ring/unicast.hpp"

namespace quorumkit::paxos::ring {

// B promised to vote on ABC. What survives a restart? The promise pins
// the entire path. The last vote can come from an earlier ballot.
struct Vote {
  Ballot ballot = 0;
  std::string command;
};

struct Disk {
  Route pinned;
  Vote vote;
};

enum class Kind : uint8_t { kPrepare, kPromise, kVote, kDecision, kPreempted };

struct Message {
  Kind kind;
  Route route;
  Vote vote = {};
  Path passed = {};
  Ballot floor = 0;  // A higher promise reported by a voter.
};

inline quorumkit_paxos_ring_route View(const Group& group, const Route& route) {
  return {group.size, route.ballot, {route.path.data(), route.path.size()}};
}

// The record format has one slot. The path starts with the coordinator.
inline quorumkit_paxos_ring_packet View(const Group& group, const Message& message) {
  return {View(group, message.route),
          message.route.path.front(),
          1,
          message.vote.ballot,
          {message.passed.data(), message.passed.size()}};
}

std::string EncodeImage(const Group& group, const Disk& disk);
Disk Recover(const Group& group, std::string_view image);
std::string EncodeMessage(const Group& group, const Message& message);
std::optional<Message> DecodeMessage(const Group& group, Peer sender, std::string_view packet);

}  // namespace quorumkit::paxos::ring
