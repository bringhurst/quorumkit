// Can Alice freeze another book while the ferry is writing one? Reserve
// space before invoking either encoder. Required Raft writes never use
// this pool. The host assigns one allowance per process and volume.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>
#include <variant>

namespace quorumkit::raft::peer {

struct CaptureLimits {
  struct Rate {
    uint64_t bytes_per_second;
    uint64_t burst_bytes;
  };

  std::size_t jobs;
  uint64_t memory_bytes;
  uint64_t staging_bytes;
  uint64_t reserve_bytes;  // Leave this much for required writes.
  std::optional<Rate> rate{};
};

struct CaptureCost {
  uint64_t memory_bytes;   // Include the frozen state, encoded record and scratch space.
  uint64_t staging_bytes;  // Include file framing and allocation rounding.
  uint64_t growth_bytes;   // Other expected log and metadata growth during this job.
};

struct Deferred {
  enum class Reason {
    kInvalid,
    kExpired,
    kContended,
    kRunning,
    kFull,
    kMemory,
    kStaging,
    kUnknownSpace,
    kReserve,
    kRate,
    kClockLimit,
    kBehind,
    kBackoff,
    kReplay
  };

  Reason reason;
  std::optional<uint64_t> retry_ms{};
};

// One clock per pool. Debits are in thousandths of a byte so repeated
// one-millisecond checks cannot lose a fraction of a byte each time.
class CaptureRate {
 public:
  explicit CaptureRate(CaptureLimits::Rate rate) : rate_(rate) {
    if (!rate.bytes_per_second || !rate.burst_bytes || rate.burst_bytes > UINT64_MAX / 1000) {
      throw std::invalid_argument("Invalid capture rate or burst");
    }
    credit_ = rate.burst_bytes * 1000;
  }

  std::optional<Deferred> Spend(uint64_t now, uint64_t bytes) noexcept {
    using Reason = Deferred::Reason;
    if (now < previous_ || bytes > rate_.burst_bytes) return Deferred{Reason::kInvalid};

    // Compare with the time to fill before multiplying an arbitrary
    // clock jump by a rate. A full bucket discards excess credit.
    const auto full = rate_.burst_bytes * 1000;
    const auto elapsed = now - previous_;
    previous_ = now;
    credit_ = elapsed >= Ticks(full - credit_) ? full : credit_ + elapsed * rate_.bytes_per_second;

    const auto cost = bytes * 1000;
    if (cost > credit_) {
      const auto delay = Ticks(cost - credit_);
      if (delay > UINT64_MAX - now) return Deferred{Reason::kClockLimit};
      return Deferred{Reason::kRate, now + delay};
    }
    credit_ -= cost;
    return std::nullopt;
  }

 private:
  uint64_t Ticks(uint64_t debt) const noexcept {
    return debt / rate_.bytes_per_second + (debt % rate_.bytes_per_second != 0);
  }

  CaptureLimits::Rate rate_;
  uint64_t previous_ = 0;
  uint64_t credit_ = 0;
};

class CapturePool {
  struct Slot {
    std::atomic<uint64_t> owner{0};
    CaptureCost cost{};
  };

  struct Ledger {
    explicit Ledger(CaptureLimits limits) : limits(limits) {
      if (limits.jobs == 0 || limits.jobs > 4096 || !limits.memory_bytes || !limits.staging_bytes ||
          limits.staging_bytes > UINT64_MAX - limits.reserve_bytes) {
        throw std::invalid_argument("Invalid capture pool limits");
      }
      if (limits.rate) rate.emplace(*limits.rate);
      slots = std::make_unique<Slot[]>(limits.jobs);
    }

    CaptureLimits limits;
    std::optional<CaptureRate> rate;
    std::unique_ptr<Slot[]> slots;
    std::atomic_flag selecting{};
  };

 public:
  // Move the permit with the last buffer or staging job. A timeout alone
  // cannot make the space available to another owner.
  class Permit {
   public:
    Permit(const Permit&) = delete;
    Permit& operator=(const Permit&) = delete;
    Permit(Permit&&) noexcept = default;
    ~Permit() {
      if (ledger_) slot_->owner.store(0, std::memory_order_release);
    }

   private:
    friend class CapturePool;
    Permit(std::shared_ptr<Ledger> ledger, Slot* slot) : ledger_(std::move(ledger)), slot_(slot) {}
    std::shared_ptr<Ledger> ledger_;
    Slot* slot_;
  };

  explicit CapturePool(CaptureLimits limits) : ledger_(std::make_shared<Ledger>(limits)) {}

  using Admission = std::variant<Permit, Deferred>;

  // The host measures free space outside the voter and accounts for
  // other processes on the volume. Charge every open permit in full.
  // Competing admissions never wait on a voter or a storage operation.
  [[nodiscard]] Admission Try(uint64_t owner, uint64_t now, uint64_t deadline, CaptureCost cost,
                              std::optional<uint64_t> free_bytes, std::optional<uint64_t> pool_ms = {}) const noexcept;

 private:
  std::shared_ptr<Ledger> ledger_;
};

}  // namespace quorumkit::raft::peer
