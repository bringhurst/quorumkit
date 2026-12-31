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
#include "quorumkit/paxos/journal.hpp"

namespace quorumkit::paxos {

// Can Alice file a second correction before the first reply arrives? Start
// one ballot with Prepare(), then Submit() several commands. Replicas can
// learn them in any order. Each Step releases a consecutive prefix.
using Peer = uint64_t;
using Slot = uint64_t;
using Ballot = uint64_t;

// A single vote can require filling every earlier hole since the cut.
// Keep at most this many live slots. A full log always starts at slot 1.
inline constexpr Slot kMaxSlots = 65536;

// Fit every position in a positive Java long. A checkpoint opens room
// for more votes without changing the absolute slot on a ticket.
inline constexpr Slot kLastSlot = INT64_MAX;
inline constexpr std::size_t kMaxGroupBytes = 255;
inline constexpr std::size_t kMaxCommandBytes = 1024;
inline constexpr Slot kSendWindow = 256;
// One recovery or retry batch counts each destination's packet bytes.
inline constexpr std::size_t kRetryBytes = 1024 * 1024;

// A full-log promise can carry every vote. Each has two 64-bit numbers,
// a tag and up to four bytes for the command length.
inline constexpr std::size_t kMaxPacketBytes = 59 + kMaxGroupBytes + kMaxSlots * (21 + kMaxCommandBytes);

// Checkpoint groups also name the state format. The disk holds the
// state and its checksum. The promise names a copy at the sender.
inline constexpr std::size_t kMaxFormatBytes = 255;
inline constexpr std::size_t kMaxStateBytes = 8 * 1024 * 1024;
inline constexpr std::size_t kMaxGenerationBytes =
    kMaxPacketBytes + 3 + 4 + kMaxFormatBytes + 8 + 8 + 4 + kMaxStateBytes + 4 + 8;

// A vote page adds the previous and last slots to the promise header.
inline constexpr std::size_t kMaxCheckpointPacketBytes =
    59 + kMaxGroupBytes + 4 + kMaxFormatBytes + 28 + 16 + kSendWindow * (21 + kMaxCommandBytes);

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

// Discard this handle and reopen the latest publication.
class Stopped final : public std::logic_error {
 public:
  Stopped() : std::logic_error("Reopen the Paxos store after a failed step") {}
};

struct Options {
  std::string group;  // Unique to this fixed membership and history.
  Peer peer;          // Zero through quorum.size - 1.
  quorumkit_paxos_configuration quorum;

  // Give every voter in a new checkpoint group the same format name.
  // Leave this out for a full log. A full log always has cut zero.
  std::optional<std::string> checkpoint_format = std::nullopt;
};

// ABC upstairs, DEF downstairs. Prepare with either floor and accept
// with AD, BE or CF. Number the peers from bit zero and use
// FamilyOptions{"book", 0, 6, {7, 56}, {9, 18, 36}}. List 1 to 64
// minimal masks per phase in increasing order. Every prepare set must
// meet every accept set. Keep this policy fixed for the whole log.
// Create, run and destroy a named-set driver on the same thread.
struct FamilyOptions {
  std::string group;
  Peer peer;
  uint64_t size;
  std::vector<uint64_t> prepares;
  std::vector<uint64_t> accepts;
  std::optional<std::string> checkpoint_format = std::nullopt;
};

// Add this to the packet and disk limits above for named sets. The
// version adds three bytes. Two tables replace two 64-bit counts.
inline constexpr std::size_t kMaxFamilyOverhead = 3 + 2 * (4 + 64 * 8) - 16;

struct Packet {
  Peer to;
  std::string bytes;
};

// A new owner can recover the marker in a higher ballot. The ticket
// keeps the ballot that started the read. Compare all three fields.
struct ReadBarrier {
  std::string group;
  Slot slot;
  Ballot ballot;

  bool operator==(const ReadBarrier&) const = default;
};

struct Decision {
  Slot slot;
  // An empty string is a command. A hole has neither a command nor a marker.
  std::optional<std::string> command;
  std::optional<ReadBarrier> barrier = std::nullopt;
};

// All commands through cut have run. Include their receipts in state.
struct Checkpoint {
  Slot cut = 0;
  std::string state;
};

// A portable copy covers application state through cut and saved results
// from results_from through cut, both inclusive. Check the application's
// retry table before relying on that range. This record cannot vote.
struct SavedBook {
  Slot cut;
  Slot results_from;
  std::string state;
};

// Share the immutable checkpoint under a fixed policy. A worker can
// encode it after a newer save or after the driver and journal close.
class CheckpointCopy final {
 public:
  [[nodiscard]] Slot Cut() const { return Image().cut; }
  [[nodiscard]] const std::string& State() const { return Image().state; }

  // The host names one lifetime of the group and certifies the first
  // covered result. Protect the record separately for remote storage.
  [[nodiscard]] std::string Encode(std::string_view instance, Slot results_from) const;

  // Check the whole record against the enrollment and expected policy.
  // The peer field of the options never enters the portable copy.
  [[nodiscard]] static SavedBook Read(Options group, std::string_view instance, std::string_view record);
  [[nodiscard]] static SavedBook Read(FamilyOptions group, std::string_view instance, std::string_view record);

 private:
  friend class Driver;
  CheckpointCopy(std::shared_ptr<const Checkpoint> checkpoint, std::string policy, std::string format);
  const Checkpoint& Image() const;

  std::shared_ptr<const Checkpoint> checkpoint_;
  std::string policy_;
  std::string format_;
};

struct Step {
  Slot submitted = 0;  // A slot assignment alone gives no receipt.
  std::vector<Packet> outgoing;
  std::vector<Decision> ready;
  bool more = false;  // Call Retry after draining this batch to send the next one.
  std::optional<ReadBarrier> started_read = std::nullopt;

  // Restore this state before applying ready or sending the packets.
  // If restoration fails, stop and reopen the peer.
  std::optional<Checkpoint> restored = std::nullopt;
};

enum class Phase { kFollower, kPreparing, kLeader };

struct Status {
  Phase phase;
  Ballot ballot;    // Zero when this peer has no active proposal ballot.
  Ballot promised;  // Highest promise on disk.
  Slot delivered;   // Last slot released, including a restored checkpoint.
  Slot cut = 0;     // Last slot covered by the checkpoint on disk.
  Slot last_open;   // Inclusive end of this voter's local window.
  std::size_t checkpoint_bytes;
  std::optional<Slot> issued;  // Leader only. Includes read markers and slots waiting for votes.

  // A hole can hold back delivery while later proposals fill the window.
  // Only a leader knows which slot it would issue next.
  [[nodiscard]] std::optional<Slot> Headroom() const {
    if (!issued) {
      return std::nullopt;
    }
    return last_open - *issued;
  }
};

// Fast and Ring Paxos borrow one store per drawing until close. Keep its
// identity and latest image across restarts. The host must rule out
// rollback, a second copy of the peer and writers in other processes.
class Store {
 public:
  virtual ~Store() = default;
  virtual std::optional<std::string> Load() = 0;  // Empty only for a new peer.

  // Atomically publish the full image. Wait for stable storage before
  // returning. Throw on failure. Never call back into the driver.
  virtual void Save(std::string image) = 0;

 private:
  template <class Storage>
  friend struct StoreLease;
  std::atomic_flag open_ = ATOMIC_FLAG_INIT;
};

// One host thread serializes calls and authenticates inbound packets. Peers
// can stop and recover. On restart, restore GetCheckpoint() if present.
// Otherwise start from the initial state. Apply each Step before moving on.
// A failed save propagates the store's exception. Further calls throw
// Stopped. Never reenter the driver during a save.
class Driver {
 public:
  // Borrow an empty journal until close. Save the peer's identity before
  // answering any requests. Keep its journal safe from rollback.
  static Driver Create(Options options, Journal& store);

  // After a crash or failed save, reopen the last published prefix.
  // A missing, damaged or foreign journal stops recovery.
  static Driver Reopen(Options options, Journal& store);

  // A group with named voting sets uses its own disk and packet headers.
  // The leader always includes its own promise and saves its own vote.
  static Driver Create(FamilyOptions options, Journal& store);
  static Driver Reopen(FamilyOptions options, Journal& store);
  ~Driver();
  Driver(Driver&&) noexcept;

  Driver(const Driver&) = delete;
  Driver& operator=(const Driver&) = delete;

  [[nodiscard]] Status GetStatus() const;
  [[nodiscard]] std::optional<Checkpoint> GetCheckpoint() const;

  // Call after applying the entire step. Return no copy until the saved
  // cut covers minimum. Full-log groups have no checkpoint to export.
  [[nodiscard]] std::optional<CheckpointCopy> PinCheckpoint(Slot minimum = 0) const;

  // Save a complete applied prefix of this group in its checkpoint format.
  // The host certifies the state at cut. The driver checks that cut advances
  // and never passes delivered. Keep processing later slots in order.
  void SaveCheckpoint(Checkpoint checkpoint);

  // Pick a fresh ballot owned by this peer. Recovery reissues old votes
  // and fills holes before assigning slots to new commands. Throws
  // BallotsExhausted before changing state if no higher ballot remains.
  [[nodiscard]] Step Prepare();

  // Requires a prepared leader. Match a decision to the submitted command
  // and slot. A later leader can fill an undecided slot with another value.
  // Throws std::logic_error without a leader, std::invalid_argument
  // for oversized commands and LogFull at the end of the live window.
  // A checkpoint can advance the window up to kLastSlot.
  [[nodiscard]] Step Submit(std::string_view command);

  // Start one fresh read on a prepared leader. Keep started_read until
  // the same ticket appears in ready. Apply through that marker before
  // reading the state. A preempted leader can lose the slot. A full log
  // throws LogFull. A retry of the read needs a new ticket.
  [[nodiscard]] Step BeginReadBarrier();

  // Drop malformed packets, packets for other groups and sender mismatches.
  [[nodiscard]] Step Receive(Peer authenticated_sender, std::string_view packet);

  // A follower asks one peer for the next gap, up to kSendWindow slots.
  // Only a leader answers. Apply each reply and ask again after progress.
  // Retry repeats a missing checkpoint page. CatchUp starts a fresh request
  // and can change sources. Neither call gives a learner a ballot.
  // A full live window needs a local checkpoint before the next request.
  // Throws LogFull in that case. Returns no packet at the last legal slot.
  [[nodiscard]] Step CatchUp(Peer source);

  // Retry a missing page of votes or checkpoint bytes. Call Prepare to
  // change sources. Without a quorum of replies, Retry starts a higher ballot
  // and can throw BallotsExhausted. A leader sends only missing accepts
  // and decisions, up to kSendWindow slots and kRetryBytes. Drain the
  // packets and call Retry again while Step.more is true. A restarted
  // follower can call CatchUp for decisions it acknowledged before a crash.
  [[nodiscard]] Step Retry();

 private:
  class State;
  explicit Driver(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

}  // namespace quorumkit::paxos
