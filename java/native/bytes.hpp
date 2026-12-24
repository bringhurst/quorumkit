#pragma once

#include <span>
#include <vector>

#include "quorumkit/raft/driver.hpp"
#include "record_io.hpp"

namespace quorumkit::raft::java {

using bytes::InvalidPacket;

// The Java bridge and Raft agree on this order for voter lists and log positions.
struct Writer : bytes::Writer {
  void Peers(std::span<const std::string> peers) {
    Count(peers.size());

    for (const auto& peer : peers) {
      Bytes(peer);
    }
  }

  void Position(LogPosition position) {
    Long(position.term);
    Long(position.index);
  }

  void Snapshot(const SnapshotMetadata& snapshot) {
    Position(snapshot.position);
    Peers(snapshot.voters.peers);
    Peers(snapshot.voters.old_peers);
  }
};

struct Reader : bytes::Reader {
  explicit Reader(std::string_view data) : bytes::Reader{data} {}

  std::vector<std::string> Peers() {
    auto left = Number(4);
    if (left > 1024) {
      throw InvalidPacket();
    }

    std::vector<std::string> result;
    while (left-- > 0) {
      result.push_back(Bytes());
    }

    return result;
  }

  LogPosition Position() { return {Number(), Number()}; }

  SnapshotMetadata Snapshot() { return {Position(), {Peers(), Peers()}}; }
};

}  // namespace quorumkit::raft::java
