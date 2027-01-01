// A has reserved space to stage the fee book. Can B start a capture on
// the same volume? A client timeout alone cannot release A's credit.
#include "capture_pool.hpp"

#include <atomic>
#include <barrier>
#include <cassert>
#include <optional>
#include <thread>
#include <type_traits>
#include <vector>

namespace quorumkit::raft::peer {
namespace {

using Permit = CapturePool::Permit;
using Reason = Deferred::Reason;
static_assert(!std::is_copy_constructible_v<Permit>);
static_assert(std::is_nothrow_move_constructible_v<Permit>);

Deferred Refused(CapturePool::Admission result, Reason reason) {
  const auto wait = std::get<Deferred>(result);
  assert(wait.reason == reason);
  return wait;
}

void RejectLimits() {
  const auto invalid = [](CaptureLimits limits) {
    try {
      const CapturePool pool(limits);
      assert(false);
    } catch (const std::invalid_argument&) {
    }
  };
  invalid({0, 1, 1, 0});
  invalid({4097, 1, 1, 0});
  invalid({1, 0, 1, 0});
  invalid({1, 1, UINT64_MAX, 1});
  invalid({1, 1, 1, 0, CaptureLimits::Rate{0, 1}});
  invalid({1, 1, 1, 0, CaptureLimits::Rate{1, UINT64_MAX}});
}

void ChargeEveryHolder() {
  const CapturePool pool({2, 100, 60, 5});
  const CaptureCost book{60, 35, 7};
  const CaptureCost sign{40, 25, 3};
  Refused(pool.Try(1, 10, 10, book, 100), Reason::kExpired);
  Refused(pool.Try(1, 10, 11, book, std::nullopt), Reason::kUnknownSpace);
  Refused(pool.Try(1, 10, 11, book, 46), Reason::kReserve);

  // The voter hands the stage to the worker. A different copy of the
  // pool still sees the reservation after A's original deadline.
  auto pending = pool.Try(1, 10, 11, book, 75);
  std::optional<Permit> worker(std::get<Permit>(std::move(pending)));
  const auto other = pool;
  Refused(other.Try(1, 12, 20, sign, 75), Reason::kRunning);
  Refused(other.Try(2, 12, 20, {41, 25, 3}, 75), Reason::kMemory);
  Refused(other.Try(2, 12, 20, {40, 26, 3}, 75), Reason::kStaging);
  Refused(other.Try(2, 12, 20, sign, 74), Reason::kReserve);

  // Both jobs, both growth allowances and the reserve fit exactly.
  const auto b = other.Try(2, 12, 20, sign, 75);
  assert(std::holds_alternative<Permit>(b));
  Refused(other.Try(3, 12, 20, sign, 75), Reason::kFull);
  std::thread done([held = std::move(worker)]() mutable { held.reset(); });
  done.join();
  assert(std::holds_alternative<Permit>(pool.Try(3, 13, 20, book, 75)));
}

// Two 64 MiB states fit on paper. Their framed files do not. Only
// one writer may enter its encoder, even with four free worker slots.
void ManyBooks(uint64_t groups) {
  constexpr uint64_t mib = 1024 * 1024;
  constexpr uint64_t reserve = 32 * mib;
  constexpr CaptureCost cost{144 * mib, 64 * mib + 4096, 4096};
  const CapturePool pool({4, 640 * mib, 256 * mib, reserve});
  const auto available = 128 * mib + reserve;
  {
    const auto first = pool.Try(1, 1, 10, cost, available);
    assert(std::holds_alternative<Permit>(first));
    for (uint64_t owner = 2; owner <= groups; ++owner) {
      Refused(pool.Try(owner, 2, 10, cost, available), Reason::kReserve);
    }
  }
  assert(std::holds_alternative<Permit>(pool.Try(groups, 3, 10, cost, available)));
}

void Overflow() {
  const CapturePool pool({2, UINT64_MAX, UINT64_MAX, 0});
  Refused(pool.Try(1, 1, 2, {1, UINT64_MAX, 1}, UINT64_MAX), Reason::kInvalid);
  const auto large = pool.Try(1, 1, 2, {UINT64_MAX - 1, UINT64_MAX - 1, 1}, UINT64_MAX);
  assert(std::holds_alternative<Permit>(large));
  Refused(pool.Try(2, 1, 2, {2, 1, 0}, UINT64_MAX), Reason::kMemory);
  Refused(pool.Try(2, 1, 2, {1, 2, 0}, UINT64_MAX), Reason::kStaging);
  Refused(pool.Try(2, 1, 2, {1, 1, 0}, UINT64_MAX), Reason::kReserve);
}

void Pace() {
  const CapturePool pool({1, 10, 10, 1, CaptureLimits::Rate{3, 3}});
  const CaptureCost full{1, 3, 0};
  const CaptureCost one{1, 1, 0};
  Refused(pool.Try(1, 0, 2000, {1, 4, 0}, 20), Reason::kInvalid);
  Refused(pool.Try(1, 0, 2000, full, 3), Reason::kReserve);
  assert(std::holds_alternative<Permit>(pool.Try(1, 0, 2000, full, 4)));

  // Asking every millisecond must give exactly the same refill tick
  // as asking once. The first returned permit did not refund its debit.
  for (uint64_t now = 0; now < 334; ++now) {
    const auto wait = Refused(pool.Try(2, now, 2000, one, 4), Reason::kRate);
    assert(wait.retry_ms == 334);
  }
  assert(std::holds_alternative<Permit>(pool.Try(2, 334, 2000, one, 4)));
  Refused(pool.Try(2, 333, 2000, one, 4), Reason::kInvalid);
  assert(Refused(pool.Try(2, 335, 2000, one, 4), Reason::kRate).retry_ms == 667);
  assert(std::holds_alternative<Permit>(pool.Try(2, UINT64_MAX - 1, UINT64_MAX, full, 4)));
  Refused(pool.Try(2, UINT64_MAX - 1, UINT64_MAX, one, 4), Reason::kClockLimit);
}

void Race() {
  // Every round starts with all slots free. Keep every winner alive
  // until all contenders have returned. Vary only the arrival order.
  constexpr int count = 16;
  const CapturePool pool({4, 9, 12, 1});
  std::barrier together(count);
  std::atomic<int> held = 0;
  std::vector<std::thread> owners;
  for (int i = 1; i <= count; ++i) {
    owners.emplace_back([&, i] {
      for (uint64_t tick = 0; tick < 50; ++tick) {
        together.arrive_and_wait();
        const auto result = pool.Try(i, tick, 50, {3, 4, 1}, 16);
        const bool granted = std::holds_alternative<Permit>(result);
        if (granted) ++held;
        together.arrive_and_wait();
        const auto active = held.load();
        assert(active > 0 && active <= 3);
        together.arrive_and_wait();
        if (granted) --held;
      }
    });
  }
  for (auto& thread : owners) thread.join();
  assert(!held);
}

}  // namespace
}  // namespace quorumkit::raft::peer

int main() {
  using namespace quorumkit::raft::peer;
  RejectLimits();
  ChargeEveryHolder();
  ManyBooks(16);
  ManyBooks(100);
  Overflow();
  Pace();
  Race();
}
