#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "quorumkit/paxos/driver.hpp"
#include "reader.hpp"

namespace quorumkit::paxos::test {

// A zero origin means no read. A missing command with a zero origin
// fills a hole. Keep the two cases distinct in every comparison.
struct Value {
  std::optional<std::string> command;
  Ballot origin = 0;

  bool operator==(const Value&) const = default;
};

struct Vote {
  Ballot ballot;
  Value value;

  bool operator==(const Vote&) const = default;
};

using Votes = std::map<Slot, Vote>;

// A promise describes the copy on disk when the voter sent the reply.
// A later save can replace the generation while the reply is in flight.
struct Copy {
  Slot cut = 0;
  uint64_t generation = 0;
  uint64_t size = 0;
  uint64_t checksum = 0;

  bool operator==(const Copy&) const = default;
};

struct Disk {
  Ballot promised = 0;
  Votes accepted;
  Copy copy = {};
  uint64_t generation = 0;
  std::string state = {};
};

struct Reply {
  Disk disk;
  Slot after = 0;
  Slot last = 0;
};

inline uint64_t Size(const Options& group) { return group.quorum.size; }
inline uint64_t Size(const FamilyOptions& group) { return group.size; }

// If the driver forgets a vote while reading its own image, who will
// notice? Decode the test's copy here. The only shared types are the
// peer's public configuration and the numbers on the wire.
class Reference : private Reader {
 public:
  static Disk Image(const auto& options, std::string_view bytes) {
    Reference in(bytes);
    if (!options.checkpoint_format) {
      in.Header("PaxosDisk1", options, options.peer);
      const auto promised = in.Integer(8);
      return {promised, in.Log(promised)};
    }

    Check(bytes.size() >= 12, "Missing generation trailer");
    Reference end(bytes.substr(bytes.size() - 12));
    Check(end.Integer(4) == bytes.size() - 12, "Wrong generation length");
    Check(end.Integer(8) == Checksum(bytes.substr(0, bytes.size() - 8)), "Wrong generation checksum");
    in.bytes_.remove_suffix(12);
    in.Header("PaxosDisk2", options, options.peer);

    Disk disk;
    disk.generation = in.Integer(8);
    disk.promised = in.Integer(8);
    const auto cut = in.Integer(8);
    const auto state = in.Bytes();
    Check(disk.generation != 0 && cut <= INT64_MAX, "Invalid generation or cut");
    Check(state.size() <= 8388608 && (cut || state.empty()), "Invalid checkpoint length");
    if (cut != 0) {
      disk.copy = {cut, disk.generation, state.size(), Checksum(state)};
      disk.state = state;
    }
    disk.accepted = in.Log(disk.promised, cut);
    return disk;
  }

  // A promise can be delayed past a restart or a new vote. Its contents
  // describe the disk at the time of the promise. Save the ballot with it.
  template <class Group>
  static std::optional<Reply> Promise(const Group& receiver, Peer sender, std::string_view packet) {
    Reference in(packet);
    const auto copy_version = std::is_same_v<Group, FamilyOptions> ? "SetPaxosCopy1" : "PaxosCopy1";
    if (receiver.checkpoint_format && Reference(packet).Bytes() == copy_version) {
      in.Header("PaxosCopy1", receiver, sender);
      return std::nullopt;
    }
    in.Header(receiver.checkpoint_format ? "Paxos2" : "Paxos1", receiver, sender);
    const auto kind = in.Integer(1);
    if (kind != 1 && kind != 6) {
      return std::nullopt;
    }

    const auto ballot = in.Integer(8);
    Check(ballot > 0 && (ballot - 1) % Size(receiver) == receiver.peer, "Promise sent to the wrong owner");
    Copy copy;
    if (receiver.checkpoint_format) {
      copy.cut = in.Integer(8);
      if (copy.cut != 0) {
        copy.generation = in.Integer(8);
        copy.size = in.Integer(4);
        copy.checksum = in.Integer(8);
        Check(copy.cut <= INT64_MAX && copy.generation != 0 && copy.size <= 8388608 && copy.checksum <= UINT32_MAX,
              "Invalid checkpoint in promise");
      }
    }

    Reply reply;
    if (kind == 6) {
      reply.after = in.Integer(8);
      reply.last = in.Integer(8);
      Check(receiver.checkpoint_format && reply.last > reply.after && reply.last <= INT64_MAX &&
                reply.last > copy.cut && reply.last - copy.cut <= 65536,
            "Wrong vote page range");
    }
    reply.disk = Disk{ballot, in.Log(ballot - 1, copy.cut), copy};
    if (receiver.checkpoint_format) {
      Check(reply.disk.accepted.size() <= 256, "Too many votes in a promise page");
    }
    return reply;
  }

 private:
  using Reader::Reader;

  void Table(const std::vector<uint64_t>& expected) {
    Check(Integer(4) == expected.size(), "Wrong number of voting sets");
    for (auto mask : expected) {
      Check(Integer(8) == mask, "Wrong voting set");
    }
  }

  template <class Group>
  void Header(std::string_view format, const Group& options, Peer sender) {
    auto version = Bytes();
    if constexpr (std::is_same_v<Group, FamilyOptions>) {
      Check(version.starts_with("Set"), "Missing voting sets");
      version.remove_prefix(3);
    }
    Check(version == format && Bytes() == options.group, "Wrong Paxos format or group");
    Check(Integer(8) == Size(options), "Wrong group size");

    if constexpr (std::is_same_v<Group, FamilyOptions>) {
      Table(options.prepares);
      Table(options.accepts);
    } else {
      Check(Integer(8) == options.quorum.prepare_count && Integer(8) == options.quorum.accept_count,
            "Wrong quorum policy");
    }

    Check(sender < Size(options) && Integer(8) == sender, "Wrong Paxos peer");
    if (options.checkpoint_format) {
      Check(Bytes() == *options.checkpoint_format, "Wrong checkpoint format");
    }
  }

  Votes Log(Ballot limit, Slot cut = 0) {
    Votes votes;
    const auto count = Integer(4);
    Check(count <= 65536, "Too many votes");
    for (uint64_t i = 0; i < count; ++i) {
      const auto slot = Integer(8);
      const auto ballot = Integer(8);
      const auto tag = Integer(1);
      Check(slot > cut && slot <= INT64_MAX && slot - cut <= 65536 && !votes.contains(slot), "Invalid slot on disk");
      Check(ballot > 0 && ballot <= limit, "Invalid vote ballot");
      Check(tag <= 2, "Invalid entry tag");

      Value value;
      if (tag == 1) {
        value.command.emplace(Bytes());
        Check(value.command->size() <= 1024, "Oversized order");
      } else if (tag == 2) {
        value.origin = Integer(8);
        Check(value.origin > 0 && value.origin <= ballot, "Invalid read origin");
      }
      votes.emplace(slot, Vote{ballot, std::move(value)});
    }
    Check(bytes_.empty(), "Trailing data in Paxos record");
    return votes;
  }
};

}  // namespace quorumkit::paxos::test
