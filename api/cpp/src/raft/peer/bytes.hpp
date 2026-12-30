#pragma once

#include <span>
#include <vector>

#include "profile.hpp"
#include "quorumkit/raft/driver.hpp"
#include "record_io.hpp"

namespace quorumkit::raft::peer {

using bytes::InvalidPacket;

// The store and packet reader share this order for voter lists and log positions.
struct Writer : bytes::Writer {
  void Peers(std::span<const std::string> peers) {
    if (peers.size() > kVoters) {
      throw InvalidPacket();
    }
    Count(peers.size());

    for (const auto& peer : peers) {
      if (!ValidName(peer)) {
        throw InvalidPacket();
      }
      Bytes(peer);
    }
  }

  void Position(LogPosition position) {
    Long(position.term);
    Long(position.index);
  }

  void Snapshot(const SnapshotMetadata& snapshot) {
    if (snapshot.voters.peers.empty()) {
      throw InvalidPacket();
    }

    Position(snapshot.position);
    Peers(snapshot.voters.peers);
    Peers(snapshot.voters.old_peers);
  }
};

struct Reader : bytes::Reader {
  explicit Reader(std::string_view data) : bytes::Reader{data} {}

  std::string Name() {
    auto name = Bytes(kName);
    if (!ValidName(name)) {
      throw InvalidPacket();
    }
    return name;
  }

  std::vector<std::string> Peers() {
    auto left = Number(4);
    if (left > kVoters) {
      throw InvalidPacket();
    }

    std::vector<std::string> result;
    while (left-- > 0) {
      result.push_back(Name());
    }
    if (!ValidRoster(result)) {
      throw InvalidPacket();
    }

    return result;
  }

  LogPosition Position() { return {Number(), Number()}; }

  SnapshotMetadata Snapshot() {
    SnapshotMetadata snapshot{Position(), {Peers(), Peers()}};
    if (snapshot.voters.peers.empty()) {
      throw InvalidPacket();
    }
    return snapshot;
  }
};

}  // namespace quorumkit::raft::peer
