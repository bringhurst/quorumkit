// Can the printer and fee book stage snapshots on the same disk?
// Reserve a slot before freezing the book. Keep it with the encoder.
#pragma once

#include <memory>
#include <optional>
#include <variant>

#include "quorumkit/raft/capture.h"
#include "quorumkit/raft/peer.hpp"

namespace quorumkit::raft {

// All owners sharing a pool use one monotone millisecond clock and
// one volume allowance. Account for other users of the disk separately.
class SnapshotPool final {
 public:
  struct Rate {
    uint64_t bytes_per_second;
    uint64_t burst_bytes;  // Must cover a whole stage.
  };

  // Maximum time on the voter clock and total visible log bytes
  // above this base while a follower still needs its suffix.
  using Grace = quorumkit_raft_snapshot_grace;

  struct Limits {
    uint32_t jobs;
    uint64_t memory_bytes;
    uint64_t staging_bytes;
    uint64_t reserve_bytes;
    std::optional<Rate> pace{};
  };

  // The caller enforces its encoder limit. Include the frozen state,
  // encoded input and all scratch buffers in host_bytes. The native
  // writer charges the image records and file framing separately.
  struct Request {
    SnapshotPolicy policy;
    SnapshotCheck check;
    uint64_t max_state_bytes;
    uint64_t host_bytes;
    uint64_t growth_bytes;
    uint64_t block_bytes;
    TimeMs deadline_ms;
    std::optional<uint64_t> free_bytes;
    uint64_t minimum = 0;          // Inclusive. Zero asks for a new cut.
    std::optional<Grace> grace{};  // Omit to keep routine captures immediate.
  };

  enum class Reason : uint8_t {
    kUnchanged = QUORUMKIT_RAFT_CAPTURE_UNCHANGED,
    kWait = QUORUMKIT_RAFT_CAPTURE_WAIT,
    kMissingBytes = QUORUMKIT_RAFT_CAPTURE_MISSING_BYTES,
    kExpired = QUORUMKIT_RAFT_CAPTURE_EXPIRED,
    kContended = QUORUMKIT_RAFT_CAPTURE_CONTENDED,
    kRunning = QUORUMKIT_RAFT_CAPTURE_RUNNING,
    kFull = QUORUMKIT_RAFT_CAPTURE_FULL,
    kMemory = QUORUMKIT_RAFT_CAPTURE_MEMORY,
    kStaging = QUORUMKIT_RAFT_CAPTURE_STAGING,
    kUnknownSpace = QUORUMKIT_RAFT_CAPTURE_UNKNOWN_SPACE,
    kReserve = QUORUMKIT_RAFT_CAPTURE_RESERVE,
    kPaced = QUORUMKIT_RAFT_CAPTURE_PACED,
    kClockLimit = QUORUMKIT_RAFT_CAPTURE_CLOCK_LIMIT,
    kBehind = QUORUMKIT_RAFT_CAPTURE_BEHIND,
    kBackoff = QUORUMKIT_RAFT_CAPTURE_BACKOFF,
    kReplay = QUORUMKIT_RAFT_CAPTURE_REPLAY,
  };

  struct Skipped {
    Reason reason;
    uint64_t base;  // Current published index on kUnchanged, zero otherwise.
    std::optional<TimeMs> retry_ms;
  };

  enum class Place : uint8_t {
    kBehind = QUORUMKIT_RAFT_DEMAND_BEHIND,
    kCovered = QUORUMKIT_RAFT_DEMAND_COVERED,
    kJoin = QUORUMKIT_RAFT_DEMAND_JOIN,
    kDefer = QUORUMKIT_RAFT_DEMAND_DEFER,
    kReady = QUORUMKIT_RAFT_DEMAND_READY,
  };

  // Multiple callers can wait for the same prefix. Only a Ticket owns
  // storage credit. Dropping a Wait has no effect on the writer.
  class Wait final {
   public:
    [[nodiscard]] uint64_t Target() const { return value_.target; }

   private:
    friend class SnapshotPool;
    explicit Wait(quorumkit_raft_capture_wait value) : value_(value) {}
    quorumkit_raft_capture_wait value_;
  };

  struct Interest {
    Place place;
    std::optional<LogPosition> base;  // Current durable cut on this voter.
    uint64_t wanted;                  // Greatest outstanding minimum, zero when idle.
    std::optional<Wait> wait;         // Present for kReady, kJoin and kDefer.
  };

  // Zero selects the current applied index. kBehind leaves the request
  // with the caller until the target applies. On kReady try Reserve
  // through wanted. Asking alone cannot start a save.
  [[nodiscard]] static Interest Ask(Peer& voter, uint64_t minimum, TimeMs now = Peer::Now()) {
    quorumkit_raft_capture_interest out;
    CheckResult(voter, quorumkit_raft_peer_request_capture(voter.Handle(), now, minimum, &out));
    return Copy(out);
  }

  // After an event or a worker completion, check the original target
  // on the same open. Only kCovered establishes a completed cut.
  [[nodiscard]] static Interest Check(Peer& voter, Wait wait, TimeMs now = Peer::Now()) {
    quorumkit_raft_capture_interest out;
    CheckResult(voter, quorumkit_raft_peer_check_capture(voter.Handle(), now, wait.value_, &out));
    return Copy(out);
  }

  // Move the ticket to the worker with an immutable application copy.
  // Dropping it cancels the reservation even after the voter closed.
  class Ticket final {
   public:
    [[nodiscard]] uint64_t Index() const { return index_; }
    [[nodiscard]] SnapshotPlan::Action Trigger() const { return trigger_; }

    // Call once on the original voter thread with the checked image.
    // Empty means the ticket expired, the voter moved past this cut
    // or the owner changed. Free all encoder buffers before dropping
    // this ticket. Destruction returns the slot even after a failed save.
    // On Busy after an unchanged save, reserve again for the retry time.
    [[nodiscard]] std::optional<LogPosition> Publish(Peer& voter, std::string_view state, TimeMs now = Peer::Now()) & {
      auto* peer = voter.Handle();
      if (!ticket_ || spent_) throw std::logic_error("Capture ticket already spent");

      spent_ = true;
      quorumkit_raft_log_position cut;
      const auto result = quorumkit_raft_peer_publish_capture(peer, now, ticket_.get(), Peer::Borrow(state), &cut);
      if (result == QUORUMKIT_RAFT_PEER_SNAPSHOT_TOO_LARGE) {
        throw std::length_error("Snapshot exceeds the declared encoder limit");
      }
      if (result == QUORUMKIT_RAFT_PEER_STALE) {
        voter.Drain();
        return std::nullopt;
      }
      voter.Finish(result);
      return LogPosition{cut.term, cut.index};
    }

   private:
    friend class SnapshotPool;
    explicit Ticket(const quorumkit_raft_capture_admission& offer)
        : index_(offer.index),
          trigger_(static_cast<SnapshotPlan::Action>(offer.trigger)),
          ticket_(offer.ticket, quorumkit_raft_capture_ticket_close) {}

    uint64_t index_;
    SnapshotPlan::Action trigger_;
    bool spent_ = false;
    std::unique_ptr<quorumkit_raft_capture_ticket, decltype(&quorumkit_raft_capture_ticket_close)> ticket_;
  };

  using Admission = std::variant<Skipped, Ticket>;

  explicit SnapshotPool(const Limits& limits) {
    if (limits.pace && (!limits.pace->bytes_per_second || !limits.pace->burst_bytes)) {
      throw std::invalid_argument("Use a positive snapshot rate and burst");
    }
    const auto rate = limits.pace.value_or(Rate{});
    const quorumkit_raft_capture_limits options{limits.jobs,          limits.memory_bytes,   limits.staging_bytes,
                                                limits.reserve_bytes, rate.bytes_per_second, rate.burst_bytes};
    quorumkit_raft_capture_pool* pool = nullptr;
    const auto result = quorumkit_raft_capture_pool_open(&options, &pool);
    if (result == QUORUMKIT_RAFT_PEER_BUSY) throw std::bad_alloc();
    if (result != QUORUMKIT_RAFT_PEER_OK) throw std::invalid_argument("Invalid snapshot pool limits");
    pool_.reset(pool);
  }

  // Call on the owner thread. Only a Ticket authorizes encoding. Freeze
  // the selected state before running another event on the voter.
  [[nodiscard]] Admission Reserve(Peer& voter, const Request& request, TimeMs now = Peer::Now()) const {
    auto* peer = voter.Handle();
    if (!voter.restore_) throw std::logic_error("Open the voter with a snapshot reader");

    const quorumkit_raft_capture_request options{Peer::Policy(request.policy),
                                                 static_cast<uint8_t>(request.check),
                                                 request.max_state_bytes,
                                                 request.host_bytes,
                                                 request.growth_bytes,
                                                 request.block_bytes,
                                                 request.minimum,
                                                 request.deadline_ms,
                                                 request.free_bytes.has_value(),
                                                 request.free_bytes.value_or(0),
                                                 false,
                                                 0,
                                                 request.grace.has_value(),
                                                 request.grace.value_or(Grace{})};
    quorumkit_raft_capture_admission out;
    CheckResult(voter, quorumkit_raft_peer_reserve_capture(peer, pool_.get(), now, &options, &out));

    if (out.ticket) return Ticket(out);
    return Skipped{static_cast<Reason>(out.outcome), out.index,
                   out.retry_ms ? std::optional{out.retry_ms} : std::nullopt};
  }

 private:
  static void CheckResult(Peer& voter, quorumkit_raft_peer_result result) {
    if (result == QUORUMKIT_RAFT_PEER_BUSY) throw Peer::Busy();
    if (result == QUORUMKIT_RAFT_PEER_STALE) throw std::invalid_argument("Wait belongs to a different voter open");
    if (result == QUORUMKIT_RAFT_PEER_INVALID) throw std::invalid_argument("Invalid Raft capture request");
    if (result != QUORUMKIT_RAFT_PEER_OK) {
      voter.Stop();
      throw Peer::Stopped();
    }
  }

  static Interest Copy(const quorumkit_raft_capture_interest& value) {
    return {static_cast<Place>(value.place), Peer::Position(value.base), value.wanted,
            value.wait.instance ? std::optional{Wait(value.wait)} : std::nullopt};
  }

  std::unique_ptr<quorumkit_raft_capture_pool, decltype(&quorumkit_raft_capture_pool_close)> pool_{
      nullptr, quorumkit_raft_capture_pool_close};
};

}  // namespace quorumkit::raft
