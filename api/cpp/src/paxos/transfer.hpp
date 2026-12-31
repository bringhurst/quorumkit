#pragma once

#include <cstdint>
#include <memory>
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

std::string EncodeTransfer(const Group& options, std::string_view format, const Transfer& value);
std::optional<Transfer> DecodeTransfer(const Group& options, std::string_view format, Peer from,
                                       std::string_view packet);

// A new ballot can name the same 8 MiB checkpoint. Compute its checksum once
// when we install it. A pin keeps those exact bytes alive through a new command
// and the next checkpoint.
class Frozen {
 public:
  explicit Frozen(Checkpoint checkpoint);

  const Checkpoint& Get() const { return *copy_; }
  std::shared_ptr<const Checkpoint> Share() const { return copy_; }
  Slot Cut() const { return copy_->cut; }
  uint32_t Checksum() const { return checksum_; }

 private:
  std::shared_ptr<const Checkpoint> copy_;
  uint32_t checksum_;
};

class Pinned {
 public:
  Pinned(Peer source, Ballot ballot, uint64_t generation, const Frozen& checkpoint);

  CopyId Id() const { return id_; }
  std::optional<Chunk> Read(Fetch request) const;

 private:
  CopyId id_;
  Frozen checkpoint_;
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
