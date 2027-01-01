// Count all outstanding reservations before starting optional local work.
#include "capture_pool.hpp"

namespace quorumkit::raft::peer {
namespace {

// Subtract before adding the next job. A value near UINT64_MAX must
// never turn an overcommitted volume into an empty one.
bool Charge(uint64_t& left, uint64_t amount) {
  if (amount > left) return false;
  left -= amount;
  return true;
}

struct Release {
  std::atomic_flag& selecting;
  ~Release() { selecting.clear(std::memory_order_release); }
};

}  // namespace

CapturePool::Admission CapturePool::Try(uint64_t owner, uint64_t now, uint64_t deadline, CaptureCost cost,
                                        std::optional<uint64_t> free_bytes,
                                        std::optional<uint64_t> pool_ms) const noexcept {
  using Reason = Deferred::Reason;
  if (!ledger_) return Deferred{Reason::kInvalid};
  const auto& limits = ledger_->limits;
  if (!owner || !cost.memory_bytes || !cost.staging_bytes || cost.memory_bytes > limits.memory_bytes ||
      cost.staging_bytes > limits.staging_bytes || cost.growth_bytes > UINT64_MAX - cost.staging_bytes ||
      (limits.rate && cost.staging_bytes > limits.rate->burst_bytes)) {
    return Deferred{Reason::kInvalid};
  }
  if (now >= deadline) return Deferred{Reason::kExpired};
  if (!free_bytes) return Deferred{Reason::kUnknownSpace};

  if (ledger_->selecting.test_and_set(std::memory_order_acquire)) return Deferred{Reason::kContended};
  const Release release{ledger_->selecting};
  auto memory = limits.memory_bytes;
  auto staging = limits.staging_bytes;
  auto volume = *free_bytes;
  if (!Charge(volume, limits.reserve_bytes)) return Deferred{Reason::kReserve};

  Slot* empty = nullptr;
  for (std::size_t i = 0; i < limits.jobs; ++i) {
    auto& slot = ledger_->slots[i];
    // Only this selector writes costs. A simultaneous release can only
    // reduce actual use. Counting that permit once more is conservative.
    const auto active = slot.owner.load(std::memory_order_acquire);
    if (!active) {
      if (!empty) empty = &slot;
      continue;
    }
    if (active == owner) return Deferred{Reason::kRunning};
    if (!Charge(memory, slot.cost.memory_bytes)) return Deferred{Reason::kMemory};
    if (!Charge(staging, slot.cost.staging_bytes)) return Deferred{Reason::kStaging};
    if (!Charge(volume, slot.cost.staging_bytes) || !Charge(volume, slot.cost.growth_bytes)) {
      return Deferred{Reason::kReserve};
    }
  }

  if (!empty) return Deferred{Reason::kFull};
  if (cost.memory_bytes > memory) return Deferred{Reason::kMemory};
  if (cost.staging_bytes > staging) return Deferred{Reason::kStaging};
  if (!Charge(volume, cost.staging_bytes) || !Charge(volume, cost.growth_bytes)) return Deferred{Reason::kReserve};

  // Debit only after the other checks. A canceled job might already
  // have written its whole stage, so releasing a slot gives no rate credit.
  if (ledger_->rate) {
    // A restart can reset one voter's clock. Only the shared clock
    // can refill a bucket that also pays for the neighboring voters.
    if (auto wait = ledger_->rate->Spend(pool_ms.value_or(now), cost.staging_bytes)) return *wait;
  }
  empty->cost = cost;
  empty->owner.store(owner, std::memory_order_release);
  return Permit(ledger_, empty);
}

}  // namespace quorumkit::raft::peer
