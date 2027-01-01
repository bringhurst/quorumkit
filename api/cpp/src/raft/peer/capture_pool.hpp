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

#include "byte_rate.hpp"

namespace quorumkit::raft::peer {

struct CaptureLimits {
  std::size_t jobs;
  uint64_t memory_bytes;
  uint64_t staging_bytes;
  uint64_t reserve_bytes;  // Leave this much for required writes.
  std::optional<ByteRate> rate{};
};

struct CaptureCost {
  uint64_t memory_bytes;   // Include the frozen state, encoded record and scratch space.
  uint64_t staging_bytes;  // Include file framing and allocation rounding.
  uint64_t growth_bytes;   // Other expected log and metadata growth during this job.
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
    std::optional<ByteBucket> rate;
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
