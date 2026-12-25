#pragma once

#include <map>
#include <variant>

#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos {

struct Marker {
  Ballot origin;

  bool operator==(const Marker&) const = default;
};

// The first case fills a hole. An empty string still runs the application.
using Entry = std::variant<std::monostate, std::string, Marker>;

struct Vote {
  Ballot ballot;
  Entry entry;
};

using Votes = std::map<Slot, Vote>;

// A crash erases the proposer and the learner. A single promise and the
// highest vote in each occupied slot are all the acceptor needs to keep.
struct Disk {
  Ballot promised = 0;
  Votes accepted;
};

enum class Kind : uint8_t { kPrepare, kPromise, kAccept, kAccepted, kDecision, kPreempted };

struct Message {
  Kind kind;
  Ballot ballot;
  Slot slot = 0;
  Entry entry = {};
  Votes votes = {};
};

std::string EncodeImage(const Options& options, const Disk& disk);
Disk Recover(const Options& options, std::string_view image);
std::string EncodeMessage(const Options& options, const Message& message);
std::optional<Message> DecodeMessage(const Options& options, Peer from, std::string_view packet);

}  // namespace quorumkit::paxos
