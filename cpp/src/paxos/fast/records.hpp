#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "quorumkit/paxos/fast/drawing.hpp"

namespace quorumkit::paxos::fast {

struct Vote {
  Ballot round = 0;
  std::string command;

  bool operator==(const Vote&) const = default;
};

struct Disk {
  Ballot promised = 0;
  Vote vote;

  bool operator==(const Disk&) const = default;
};

enum class Kind : uint8_t { kPrepare, kPromise, kPreempted, kOpen, kAccept, kVoted };

// The promise carries the last vote. A refusal carries a higher floor.
// An open invitation names only its round. A fixed proposal and a saved
// vote name both the round and the command.
struct Message {
  Kind kind;
  Ballot round;
  Vote vote = {};
  Ballot floor = 0;

  bool operator==(const Message&) const = default;
};

std::string EncodeImage(const Group& group, const Disk& disk);
Disk DecodeImage(const Group& group, std::string_view image);
std::string EncodeMessage(const Group& group, const Message& message);
std::optional<Message> DecodeMessage(const Group& group, Peer sender, std::string_view packet);

}  // namespace quorumkit::paxos::fast
