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

// The selector adds one job at a time. Any thread can return a slot.
// Use sequentially consistent counters so a reporter can check the same
// interval across all fields without ever acquiring the selector.
struct Counters {
  std::atomic<size_t> jobs{};
  std::atomic<uint64_t> bytes{};
  std::atomic<size_t> peak_jobs{};
  std::atomic<uint64_t> peak_bytes{};
  std::atomic<size_t> waiting{};

  std::atomic<size_t> writers{};
  std::atomic<uint64_t> revision{};
  std::atomic<bool> exhausted{};

  struct Change {
    explicit Change(Counters& counts) : counts(counts) { ++counts.writers; }
    Change(const Change&) = delete;
    Change& operator=(const Change&) = delete;

    ~Change() {
      // A reader can pause for any length of time. After a wrap, stop
      // reporting samples. Admission still uses the current counts.
      if (counts.revision.fetch_add(1) == UINT64_MAX) counts.exhausted = true;
      --counts.writers;
    }
    Counters& counts;
  };

  std::optional<OfferUsage> Read() const {
    const auto before = revision.load();
    const OfferUsage sample{jobs, bytes, peak_jobs, peak_bytes, waiting};

    // A writer that touched a field has either advanced the revision
    // or is still counted here. Read the writer count first.
    if (writers.load() || revision.load() != before || exhausted.load()) return std::nullopt;
    return sample;
  }
};

}  // namespace

struct OfferPool::Permit {
  Permit(std::shared_ptr<Counters> counters, uint64_t cost) : counts(std::move(counters)), cost(cost) {
    const auto jobs = ++counts->jobs;
    const auto bytes = counts->bytes.fetch_add(cost) + cost;

    // Only the selector raises either peak. They can occur on different jobs.
    counts->peak_jobs = std::max(jobs, counts->peak_jobs.load());
    counts->peak_bytes = std::max(bytes, counts->peak_bytes.load());
  }

  Permit(const Permit&) = delete;
  Permit& operator=(const Permit&) = delete;

  ~Permit() {
    const Counters::Change change{*counts};
    counts->bytes -= cost;
    --counts->jobs;
  }

  std::shared_ptr<Counters> counts;
  uint64_t cost;
};

struct OfferPool::Voter {
  explicit Voter(std::shared_ptr<Counters> counts) : counts(std::move(counts)) {}
  Voter(const Voter&) = delete;
  Voter& operator=(const Voter&) = delete;

  ~Voter() {
    if (queued) {
      const Counters::Change change{*counts};
      Leave();
    }
  }

  // Only the selector changes a live voter's place. Its reference
  // keeps the final release from running until the change is complete.
  void Join() {
    queued = true;
    ++counts->waiting;
  }

  void Leave() {
    queued = false;
    --counts->waiting;
  }

  std::shared_ptr<Counters> counts;
  bool queued = false;
};

struct OfferPool::Ledger {
  struct Wait {
    std::weak_ptr<Voter> owner;
    uint64_t checked;
  };

  Ledger(OfferLimits limits, Clock clock) : limits(limits), clock(clock) {
    // Even a one-voter book can later need a full joint roster. A
    // 32-bit copy count times a legal packet fits in 64 bits.
    if (!limits.jobs || limits.jobs > kMaxJobs || !limits.turn_ms || !limits.packet_copies ||
        limits.bytes < Cost(kImage, kImage + kInstallHeader)) {
      throw std::invalid_argument("Invalid Raft snapshot transfer pool limits");
    }
    waiting.reserve(kMaxWaiting);
  }

  uint64_t Cost(size_t image, size_t packet) const {
    return image + static_cast<uint64_t>(packet) * limits.packet_copies;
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
      if (now < since || now - since < limits.turn_ms) return false;
      voter->Leave();
      return true;
    });

    if (room && (waiting.empty() || waiting.front().owner.lock() == owner)) {
      if (!waiting.empty()) {
        owner->Leave();
        waiting.erase(waiting.begin());
      }
      available.reset();
      return true;
    }

    for (auto& wait : waiting) {
      if (wait.owner.lock() == owner) {
        wait.checked = std::max(wait.checked, now);
        return false;
      }
    }
    if (waiting.size() < kMaxWaiting) {
      waiting.push_back({owner, now});
      owner->Join();
    }
    return false;
  }

  OfferLimits limits;
  Clock clock;
  std::chrono::steady_clock::time_point origin = std::chrono::steady_clock::now();
  std::shared_ptr<Counters> counts = std::make_shared<Counters>();
  std::vector<Wait> waiting;
  std::optional<uint64_t> available;
  std::atomic_flag selecting{};
  std::atomic<int> direction{-1};
};

OfferPool::OfferPool(OfferLimits limits, Clock clock) : ledger_(std::make_shared<Ledger>(limits, clock)) {}

OfferPool::Owner OfferPool::Attach(Direction direction) const {
  auto owner = std::make_shared<Voter>(ledger_->counts);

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
  if (!owner || owner->counts != ledger_->counts || !image || image > kImage || packet < image ||
      packet - image > kInstallHeader) {
    return {};
  }

  auto& ledger = *ledger_;
  if (ledger.selecting.test_and_set(std::memory_order_acquire)) return {};
  const Release release{ledger.selecting};

  // Remove the wait and debit the slot in the same observable turn.
  const Counters::Change change{*ledger.counts};

  auto now = owner_ms;
  if (ledger.clock == Clock::kMonotonic) {
    const auto elapsed = std::chrono::steady_clock::now() - ledger.origin;
    now = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
  }

  // The selector excludes other admissions. Concurrent releases can
  // only increase the available space between this check and the debit.
  const auto cost = ledger.Cost(image, packet);
  const bool room =
      ledger.counts->jobs.load() < ledger.limits.jobs && cost <= ledger.limits.bytes - ledger.counts->bytes.load();
  if (!ledger.Turn(owner, now, room)) return {};

  return std::make_shared<const Permit>(ledger.counts, cost);
}

std::optional<OfferUsage> OfferPool::Usage() const noexcept { return ledger_->counts->Read(); }

}  // namespace quorumkit::raft::peer
