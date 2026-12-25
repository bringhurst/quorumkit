#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "quorumkit/paxos.h"

namespace quorumkit::paxos {

// Can the shop sell the next name before the first receipt arrives? Start
// one ballot with Prepare(), then Submit() several orders. Replicas can
// learn them in any order. Each Step releases a consecutive prefix.
using Peer = uint64_t;
using Slot = uint64_t;
using Ballot = uint64_t;

// A single vote for the last slot can require filling every earlier hole.
// Reserve room for a full command at every slot. Two sparse logs can
// contribute different votes to the same takeover.
inline constexpr Slot kMaxSlots = 65536;
inline constexpr std::size_t kMaxGroupBytes = 255;
inline constexpr std::size_t kMaxCommandBytes = 1024;
inline constexpr Slot kSendWindow = 256;

// Each vote has two 64-bit numbers, a tag and a four-byte length. The
// largest record is a disk image. A full promise uses three fewer bytes.
inline constexpr std::size_t kMaxImageBytes = 62 + kMaxGroupBytes + kMaxSlots * (21 + kMaxCommandBytes);
inline constexpr std::size_t kMaxPacketBytes = kMaxImageBytes - 3;

// These two refusals leave the peer ready to serve other requests. A
// voter can still answer a prepare after using its last local ballot.
class BallotsExhausted final : public std::overflow_error {
 public:
  BallotsExhausted() : std::overflow_error("Paxos ballots exhausted") {}
};

class LogFull final : public std::length_error {
 public:
  LogFull() : std::length_error("Paxos log full") {}
};

// Discard this handle and recover the latest complete image.
class Stopped final : public std::logic_error {
 public:
  Stopped() : std::logic_error("Reopen the Paxos store after a failed step") {}
};

struct Options {
  std::string group;  // Unique to this fixed membership and history.
  Peer peer;          // Zero through quorum.size - 1.
  quorumkit_paxos_configuration quorum;
};

struct Packet {
  Peer to;
  std::string bytes;
};

struct Decision {
  Slot slot;
  // A new leader can fill a hole with a no-op. An empty string is a real command.
  std::optional<std::string> command;
};

struct Step {
  Slot submitted = 0;  // A slot assignment alone gives no receipt.
  std::vector<Packet> outgoing;
  std::vector<Decision> ready;
  bool more = false;  // Call Retry after draining this batch to send the next one.
};

enum class Phase { kFollower, kPreparing, kLeader };

struct Status {
  Phase phase;
  Ballot ballot;    // Zero when this peer has no active proposal ballot.
  Ballot promised;  // Highest promise on disk.
  Slot delivered;   // Last slot released to the application since startup.
};

// The driver borrows one store until close. Keep its identity and latest
// image across restarts. The host must rule out rollback, a second copy
// of the peer and writers in other processes.
class Store {
 public:
  virtual ~Store() = default;
  virtual std::optional<std::string> Load() = 0;  // Empty only for a new peer.

  // Atomically publish the full image. Wait for stable storage before
  // returning. Throw on failure. Never call back into the driver.
  virtual void Save(std::string image) = 0;

 private:
  friend class Driver;
  std::atomic_flag open_ = ATOMIC_FLAG_INIT;
};

// One host thread serializes calls and authenticates inbound packets. Peers
// can stop and recover. The application replays from its initial state on
// each restart. Keep the complete log for the life of this experiment.
// A failed save propagates the store's exception. Further calls throw
// Stopped. Never reenter the driver during a save.
class Driver {
 public:
  // Start a new peer once. Save its identity before answering a request.
  static Driver Create(Options options, Store& store);

  // After a crash or failed save, reopen the complete surviving image.
  // A missing, damaged or foreign image stops recovery.
  static Driver Reopen(Options options, Store& store);
  ~Driver();
  Driver(Driver&&) noexcept;

  Driver(const Driver&) = delete;
  Driver& operator=(const Driver&) = delete;

  [[nodiscard]] Status GetStatus() const;

  // Pick a fresh ballot owned by this peer. Recovery reissues old votes
  // and fills holes before assigning slots to new commands. Throws
  // BallotsExhausted before changing state if no higher ballot remains.
  [[nodiscard]] Step Prepare();

  // Requires a prepared leader. Match a decision to the submitted command
  // and slot. A later leader can fill an undecided slot with another value.
  // Throws std::logic_error without a leader, std::invalid_argument
  // for oversized commands and LogFull when all slots have been used.
  [[nodiscard]] Step Submit(std::string_view command);

  // Drop malformed packets, packets for other groups and sender mismatches.
  [[nodiscard]] Step Receive(Peer authenticated_sender, std::string_view packet);

  // A preparing peer starts a higher ballot. A leader sends up to
  // kSendWindow slots. While Step.more is true, drain the packets and
  // call Retry again. A new pass starts at slot one. A fresh ballot
  // can fail with BallotsExhausted just like Prepare.
  [[nodiscard]] Step Retry();

 private:
  class State;
  explicit Driver(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

}  // namespace quorumkit::paxos
