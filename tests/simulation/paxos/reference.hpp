#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos::test {

// If the driver forgets a vote while reading its own image, who will
// notice? Decode the test's copy here. The only shared types are the
// peer's public configuration and the numbers on the wire.
inline void Check(bool condition, const char* problem) {
  if (!condition) {
    throw std::runtime_error(problem);
  }
}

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

struct Disk {
  Ballot promised = 0;
  Votes accepted;
};

class Reference {
 public:
  static Disk Image(const Options& options, std::string_view bytes) {
    Reference in(bytes);
    in.Header("PaxosDisk1", options, options.peer);
    const auto promised = in.Integer(8);
    return {promised, in.Log(promised)};
  }

  // A promise can be delayed past a restart or a new vote. Its contents
  // describe the disk at the time of the promise. Save the ballot with it.
  static std::optional<Disk> Promise(const Options& receiver, Peer sender, std::string_view packet) {
    Reference in(packet);
    in.Header("Paxos1", receiver, sender);
    if (in.Integer(1) != 1) {
      return std::nullopt;
    }

    const auto ballot = in.Integer(8);
    Check(ballot > 0 && (ballot - 1) % receiver.quorum.size == receiver.peer, "Promise sent to the wrong owner");
    return Disk{ballot, in.Log(ballot - 1)};
  }

 private:
  explicit Reference(std::string_view bytes) : bytes_(bytes) {}

  std::string_view Take(size_t count) {
    Check(count <= bytes_.size(), "Short Paxos record");
    const auto field = bytes_.substr(0, count);
    bytes_.remove_prefix(count);
    return field;
  }

  uint64_t Integer(size_t width) {
    uint64_t number = 0;
    for (unsigned char byte : Take(width)) {
      number = 256 * number + byte;
    }
    return number;
  }

  std::string_view Bytes() { return Take(Integer(4)); }

  void Header(std::string_view format, const Options& options, Peer sender) {
    Check(Bytes() == format && Bytes() == options.group, "Wrong Paxos format or group");
    Check(Integer(8) == options.quorum.size && Integer(8) == options.quorum.prepare_count &&
              Integer(8) == options.quorum.accept_count,
          "Wrong quorum policy");
    Check(sender < options.quorum.size && Integer(8) == sender, "Wrong Paxos peer");
  }

  Votes Log(Ballot limit) {
    Votes votes;
    const auto count = Integer(4);
    Check(count <= 65536, "Too many votes");
    for (uint64_t i = 0; i < count; ++i) {
      const auto slot = Integer(8);
      const auto ballot = Integer(8);
      const auto tag = Integer(1);
      Check(slot > 0 && slot <= 65536 && !votes.contains(slot), "Invalid slot on disk");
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

  std::string_view bytes_;
};

}  // namespace quorumkit::paxos::test
