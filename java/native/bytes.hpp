#pragma once

#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

#include "quorumkit/raft/driver.hpp"

namespace quorumkit::raft::java {

// Match DataInputStream. Strings use UTF-8 with a four byte length.
struct Writer {
  std::string data;

  void Byte(uint8_t n) { data.push_back(static_cast<char>(n)); }

  void Count(std::size_t n) {
    if (n > std::numeric_limits<int32_t>::max()) {
      throw std::length_error("Record too large");
    }

    for (int shift = 24; shift >= 0; shift -= 8) {
      Byte(n >> shift);
    }
  }

  void Long(uint64_t n) {
    for (int shift = 56; shift >= 0; shift -= 8) {
      Byte(n >> shift);
    }
  }

  void Bytes(std::string_view bytes) {
    Count(bytes.size());
    data.append(bytes);
  }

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

struct InvalidPacket : std::runtime_error {
  InvalidPacket() : std::runtime_error("Invalid packet") {}
};

struct Reader {
  std::string_view data;

  void End() const {
    if (!data.empty()) {
      throw InvalidPacket();
    }
  }

  uint8_t Byte() {
    if (data.empty()) {
      throw InvalidPacket();
    }

    const uint8_t value = data.front();
    data.remove_prefix(1);
    return value;
  }

  uint64_t Number(int width = 8) {
    uint64_t result = 0;

    for (int i = 0; i < width; ++i) {
      result = (result << 8) | Byte();
    }

    return result;
  }

  std::string Bytes() {
    const auto size = Number(4);
    if (size > data.size()) {
      throw InvalidPacket();
    }

    std::string result(data.substr(0, size));
    data.remove_prefix(size);
    return result;
  }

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
