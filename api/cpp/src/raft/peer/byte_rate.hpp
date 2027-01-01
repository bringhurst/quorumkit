// How soon can a writer or sender pay for a whole image?
// Give local staging and remote transfers separate buckets and clocks.
#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>

namespace quorumkit::raft::peer {

struct ByteRate {
  uint64_t bytes_per_second;
  uint64_t burst_bytes;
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

// Debits are in thousandths of a byte so repeated one-millisecond
// checks cannot lose a fraction of a byte each time.
class ByteBucket {
 public:
  explicit ByteBucket(ByteRate rate) : rate_(rate) {
    if (!rate.bytes_per_second || !rate.burst_bytes || rate.burst_bytes > UINT64_MAX / 1000) {
      throw std::invalid_argument("Invalid snapshot rate or burst");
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

  ByteRate rate_;
  uint64_t previous_ = 0;
  uint64_t credit_ = 0;
};

}  // namespace quorumkit::raft::peer
