#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "records.hpp"

namespace quorumkit::paxos {

// B promises a checkpoint through slot 12. It saves a newer one before
// C can fetch the second page. Which copy must B serve? Name the exact
// generation from the promise and pin its bytes for that ballot.
inline constexpr uint32_t kChunkBytes = 64 * 1024;

struct CopyId {
  Peer source;
  Ballot ballot;
  uint64_t generation;
  Slot cut;
  uint32_t size;
  uint32_t checksum;

  bool operator==(const CopyId&) const = default;
};

struct Fetch {
  CopyId copy;
  uint32_t offset;

  bool operator==(const Fetch&) const = default;
};

struct Chunk {
  Fetch request;
  std::string bytes;
};

using Transfer = std::variant<Fetch, Chunk>;

std::string EncodeTransfer(const Options& options, std::string_view format, const Transfer& value);
std::optional<Transfer> DecodeTransfer(const Options& options, std::string_view format, Peer from,
                                       std::string_view packet);

// A voter keeps one pin until the next ballot or a restart. The source
// has its own disk and can keep voting during the transfer.
class Pinned {
 public:
  Pinned(Peer source, Ballot ballot, uint64_t generation, const Checkpoint& checkpoint);

  CopyId Id() const { return id_; }
  std::optional<Chunk> Read(Fetch request) const;

 private:
  CopyId id_;
  std::string bytes_;
};

// One request at a time. Losing a packet leaves Next() unchanged. Drop
// this object on preemption. A later ballot starts with a new promise.
class Download {
 public:
  explicit Download(CopyId copy);

  std::optional<Fetch> Next() const;
  std::optional<Checkpoint> Receive(const Chunk& chunk);

 private:
  CopyId id_;
  std::string bytes_;
  bool done_ = false;
};

}  // namespace quorumkit::paxos
