// Give the oldest waiting voter the next free transfer slot. A voter
// that steps down can stop asking, so its turn must eventually expire.
#include "offer_pool.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <stdexcept>
#include <vector>

#include "profile.hpp"

namespace quorumkit::raft::peer {
namespace {

constexpr size_t kMaxJobs = 4096;
constexpr size_t kMaxWaiting = 4096;

struct Release {
  std::atomic_flag& selecting;
  ~Release() { selecting.clear(std::memory_order_release); }
};

}  // namespace

struct OfferPool::Ledger {
  struct Wait {
    std::weak_ptr<const Voter> owner;
    uint64_t checked;
  };

  Ledger(OfferLimits limits, Clock clock) : limits(limits), clock(clock) {
    // Even a one-voter book can later need a full joint roster. A
    // 32-bit copy count times a legal packet fits in 64 bits.
    if (!limits.jobs || limits.jobs > kMaxJobs || !limits.turn_ms || !limits.packet_copies ||
        limits.bytes < Cost(kImage, kImage + kInstallHeader)) {
      throw std::invalid_argument("Invalid Raft snapshot transfer pool limits");
    }
    active.reserve(limits.jobs);
    waiting.reserve(kMaxWaiting);
  }

  uint64_t Cost(size_t image, size_t packet) const {
    return image + static_cast<uint64_t>(packet) * limits.packet_copies;
  }

  OfferUsage Count() const {
    OfferUsage usage{.peak_jobs = peak_jobs, .peak_bytes = peak_bytes};
    for (const auto& slot : active) {
      // Only the selector can add a job. If the last buffer disappears
      // during this pass we may count it once more, which is safe.
      if (auto permit = slot.lock()) {
        ++usage.jobs;
        usage.bytes += permit->bytes;
      }
    }
    usage.waiting = std::ranges::count_if(waiting, [](const Wait& w) { return !w.owner.expired(); });
    return usage;
  }

  bool Turn(const Owner& owner, uint64_t now, bool room) {
    // Start the grace period when a sender first sees room. Time spent
    // behind a full pool cannot cost a quiet voter its place in line.
    if (room && !available) available = now;

    std::erase_if(waiting, [&](const Wait& wait) {
      const auto voter = wait.owner.lock();
      if (!voter) return true;
      if (!available || voter == owner) return false;
      const auto since = std::max(*available, wait.checked);
      return now >= since && now - since >= limits.turn_ms;
    });

    if (room && (waiting.empty() || waiting.front().owner.lock() == owner)) {
      if (!waiting.empty()) waiting.erase(waiting.begin());
      available.reset();
      return true;
    }

    for (auto& wait : waiting) {
      if (wait.owner.lock() == owner) {
        wait.checked = std::max(wait.checked, now);
        return false;
      }
    }
    if (waiting.size() < kMaxWaiting) waiting.push_back({owner, now});
    return false;
  }

  OfferLimits limits;
  Clock clock;
  std::chrono::steady_clock::time_point origin = std::chrono::steady_clock::now();
  std::vector<std::weak_ptr<const OfferPermit>> active;
  std::vector<Wait> waiting;
  std::optional<uint64_t> available;
  size_t peak_jobs = 0;
  uint64_t peak_bytes = 0;
  std::atomic_flag selecting{};
  std::atomic<int> direction{-1};
};

OfferPool::OfferPool(OfferLimits limits, Clock clock) : ledger_(std::make_shared<Ledger>(limits, clock)) {}

OfferPool::Owner OfferPool::Attach(Direction direction) const {
  auto owner = std::make_shared<const Voter>();
  // Concurrent first attachments may agree on one direction. A pool
  // keeps this choice even after its last voter closes.
  const auto side = static_cast<int>(direction);
  int unset = -1;
  if (!ledger_->direction.compare_exchange_strong(unset, side) && unset != side) {
    throw std::invalid_argument("Use separate transfer pools for sending and receiving");
  }
  return owner;
}

OfferPool::Credit OfferPool::Try(const Owner& owner, size_t image, size_t packet, uint64_t owner_ms) const {
  if (!owner || !image || image > kImage || packet < image || packet - image > kInstallHeader) return {};
  auto& ledger = *ledger_;
  if (ledger.selecting.test_and_set(std::memory_order_acquire)) return {};
  const Release release{ledger.selecting};

  auto now = owner_ms;
  if (ledger.clock == Clock::kMonotonic) {
    const auto elapsed = std::chrono::steady_clock::now() - ledger.origin;
    now = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
  }

  const auto usage = ledger.Count();
  const auto cost = ledger.Cost(image, packet);

  // Only admission fills a slot. It also resets the turn clock. A
  // later request too large for the free bytes must not reset it again.
  const bool room = usage.jobs < ledger.limits.jobs && cost <= ledger.limits.bytes - usage.bytes;
  if (!ledger.Turn(owner, now, room)) return {};

  auto permit = std::make_shared<const OfferPermit>(OfferPermit{cost});
  std::erase_if(ledger.active, [](const auto& slot) { return slot.expired(); });
  ledger.active.emplace_back(permit);
  ledger.peak_bytes = std::max(ledger.peak_bytes, usage.bytes + cost);
  ledger.peak_jobs = std::max(ledger.peak_jobs, usage.jobs + 1);
  return permit;
}

std::optional<OfferUsage> OfferPool::Usage() const noexcept {
  if (ledger_->selecting.test_and_set(std::memory_order_acquire)) return std::nullopt;
  const Release release{ledger_->selecting};
  return ledger_->Count();
}

}  // namespace quorumkit::raft::peer
