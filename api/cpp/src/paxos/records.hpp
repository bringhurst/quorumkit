#pragma once

#include <map>
#include <variant>

#include "group.hpp"

namespace quorumkit::paxos {

// Cut zero also covers a full-log group. Once we reach the last
// representable slot even a checkpoint cannot open another one.
inline Slot LastOpenSlot(Slot cut) { return cut >= kLastSlot - kMaxSlots ? kLastSlot : cut + kMaxSlots; }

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

// The local promise and the highest vote in each open slot stay with
// this voter when it installs another peer's checkpoint.
struct Disk {
  Ballot promised = 0;
  Votes accepted;
};

// Both a live request and a vote on disk need the same entry comparison.
inline quorumkit_paxos_vote_action CheckVote(const Disk& disk, Slot cut, Slot slot, Ballot ballot, const Entry& entry) {
  const auto old = disk.accepted.find(slot);
  const bool present = old != disk.accepted.end();
  const auto previous = present ? old->second.ballot : 0;
  const bool same = present && old->second.entry == entry;

  return quorumkit_paxos_check_vote(cut, slot, disk.promised, previous, ballot, same);
}

struct Generation {
  uint64_t number;
  Checkpoint checkpoint;
  Disk suffix;
};

// Stage the replacement from the current disk. Keep the old generation
// live until the store finishes publishing all the new bytes.
std::string EncodeGeneration(const Group& options, std::string_view format, uint64_t number,
                             const Checkpoint& checkpoint, const Disk& disk);
Generation RecoverGeneration(const Group& options, std::string_view format, std::string_view image);

enum class Kind : uint8_t {
  kPrepare,
  kPromise,
  kAccept,
  kAccepted,
  kDecision,
  kPreempted,
  kVotePage,
  kFetchVotes,
  kMissing,
  kOffer,
  kReceived
};

// One checkpoint offered by one promise. The source and ballot also
// identify the only peers that can serve and fetch its pages.
struct CopyId {
  Peer source;
  Ballot ballot;
  uint64_t generation;
  Slot cut;
  uint32_t size;
  uint32_t checksum;

  bool operator==(const CopyId&) const = default;
};

struct Message {
  Kind kind;
  Ballot ballot;
  Slot slot = 0;
  Entry entry = {};
  Votes votes = {};
  std::optional<CopyId> copy = std::nullopt;

  // A vote page starts after slot and belongs to a promise through last.
  // A learner asks for decisions from slot through last, both included.
  Slot last = 0;
};

std::string EncodeImage(const Group& options, const Disk& disk);
Disk Recover(const Group& options, std::string_view image);
std::string EncodeMessage(const Group& options, const Message& message, std::string_view format = {});
std::optional<Message> DecodeMessage(const Group& options, Peer from, std::string_view packet,
                                     std::string_view format = {});

}  // namespace quorumkit::paxos
