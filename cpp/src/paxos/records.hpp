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

// One group uses one application format. The state includes the receipts
// through cut. Each voter owns the promise and votes in its own suffix.
struct Checkpoint {
  Slot cut = 0;
  std::string state;
};

struct Generation {
  uint64_t number;
  Checkpoint checkpoint;
  Disk suffix;
};

inline constexpr std::size_t kMaxFormatBytes = 255;
inline constexpr std::size_t kMaxStateBytes = 8 * 1024 * 1024;

// Add the format, generation, cut, state, body length and checksum to
// the space for a full vote table. Both names have a four-byte length.
inline constexpr std::size_t kMaxGenerationBytes =
    kMaxImageBytes + 4 + kMaxFormatBytes + 8 + 8 + 4 + kMaxStateBytes + 4 + 8;

// Stage the replacement from the current disk. Keep the old generation
// live until the store finishes publishing all the new bytes.
std::string EncodeGeneration(const Options& options, std::string_view format, uint64_t number,
                             const Checkpoint& checkpoint, const Disk& disk);
Generation RecoverGeneration(const Options& options, std::string_view format, std::string_view image);

enum class Kind : uint8_t { kPrepare, kPromise, kAccept, kAccepted, kDecision, kPreempted };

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
};

std::string EncodeImage(const Options& options, const Disk& disk);
Disk Recover(const Options& options, std::string_view image);
std::string EncodeMessage(const Options& options, const Message& message, std::string_view format = {});
std::optional<Message> DecodeMessage(const Options& options, Peer from, std::string_view packet,
                                     std::string_view format = {});

}  // namespace quorumkit::paxos
