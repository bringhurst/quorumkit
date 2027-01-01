// The ferry missed its reply. Can the same voter spend every free
// slot on retries while a hundred other fee books wait to send?
#include "offer_pool.hpp"

#include <atomic>
#include <barrier>
#include <cassert>
#include <stdexcept>
#include <thread>
#include <vector>

#include "profile.hpp"

namespace quorumkit::raft::peer {
namespace {

constexpr uint64_t kPacketBytes = kImage + kInstallHeader;
constexpr uint64_t kFull = kImage + 2 * kPacketBytes;

OfferPool::Owner Open(const OfferPool& pool) { return pool.Attach(OfferPool::Direction::kSend); }

void CheckLimits() {
  const auto invalid = [](OfferLimits limits) {
    try {
      const OfferPool pool(limits);
      assert(false);
    } catch (const std::invalid_argument&) {
    }
  };
  invalid({0, kFull, 2, 100});
  invalid({4097, kFull, 2, 100});
  invalid({1, kFull - 1, 2, 100});
  invalid({1, kFull, 0, 100});
  invalid({1, kFull, 2, 0});

  const OfferPool pool({4096, UINT64_MAX, UINT32_MAX, 100});
  const auto a = Open(pool);
  const OfferPool other({1, kFull, 2, 100});
  assert(!pool.Try(Open(other), kImage, kPacketBytes, 0));
  assert(!pool.Try(a, kImage + 1, kPacketBytes, 0));
  assert(!pool.Try(a, kImage, SIZE_MAX, 0));
  assert(!pool.Try(a, kImage, kImage - 1, 0));
  assert(!pool.Try(a, 0, 1, 0));
  assert(!pool.Try({}, kImage, kPacketBytes, 0));
  const auto held = pool.Try(a, kImage, kPacketBytes, 0);
  assert(held && pool.Usage()->bytes == kImage + UINT32_MAX * kPacketBytes);
}

void LastCopy() {
  // Charge one image and two packets per job. The second image is 100
  // bytes with a 25-byte header. One extra route byte no longer fits.
  const OfferPool pool({3, kFull + 350, 2, 100});
  const auto other = pool;
  const auto b = Open(other);
  auto a = Open(pool);
  auto packet = pool.Try(a, kImage, kPacketBytes, 10);
  assert(packet);
  auto ticket = packet;
  a.reset();
  ticket.reset();
  assert(!other.Try(b, 100, 126, 20));
  auto second = other.Try(b, 100, 125, 21);
  assert(second);
  const auto full = pool.Usage().value();
  assert(full.bytes == kFull + 350 && full.jobs == 2 && full.waiting == 0);

  std::thread worker([held = std::move(packet)]() mutable { held.reset(); });
  worker.join();
  assert(pool.Usage()->bytes == 350);
  second.reset();
  const auto idle = other.Usage().value();
  assert(idle.jobs == 0 && idle.bytes == 0 && idle.peak_jobs == 2 && idle.peak_bytes == full.bytes);
}

void Rotate(size_t groups) {
  const OfferPool pool({1, kFull, 2, 50}, OfferPool::Clock::kSharedTicks);
  std::vector<OfferPool::Owner> voters;
  for (size_t i = 0; i < groups; ++i) voters.push_back(Open(pool));
  auto first = pool.Try(voters.front(), 1000, 1050, 1);
  assert(first);
  for (size_t i = 1; i < groups; ++i) {
    assert(!pool.Try(voters[i], 10, 60, 2));
    assert(!pool.Try(voters[i], 10, 60, 3));
  }
  assert(pool.Usage()->waiting == groups - 1);

  // The first packet outlived every turn. Give each waiting voter
  // a chance to wake before the first voter gets a retry.
  first.reset();
  for (size_t i = 1; i < groups; ++i) {
    assert(!pool.Try(voters.front(), 1000, 1050, 1000 + i));
    assert(pool.Try(voters[i], 10, 60, 1000 + i));
  }
  assert(pool.Try(voters.front(), 1000, 1050, 2000));
  assert(!pool.Usage()->waiting);
}

void StoppedOrQuiet() {
  const OfferPool pool({1, kFull, 2, 50}, OfferPool::Clock::kSharedTicks);
  const auto a = Open(pool);
  auto b = Open(pool);
  const auto c = Open(pool);
  auto first = pool.Try(a, 100, 125, 0);
  assert(first);
  assert(!pool.Try(b, 100, 125, 1));
  assert(!pool.Try(c, 100, 125, 2));
  b.reset();
  first.reset();
  assert(pool.Usage()->waiting == 1);
  assert(pool.Try(c, 100, 125, 3));

  // C steps down with its sender still open. A can retry after one
  // turn. Use subtraction so a large clock reading never wraps.
  first = pool.Try(a, 100, 125, 4);
  assert(first && !pool.Try(c, 100, 125, 5));
  first.reset();
  assert(!pool.Try(a, 100, 125, UINT64_MAX - 50));
  assert(!pool.Try(a, 100, 125, UINT64_MAX - 1));
  assert(pool.Try(a, 100, 125, UINT64_MAX));
}

// Two offices configure the same allowance in opposite directions.
// The first attachment fixes the direction for the life of the pool.
void FirstAttachment() {
  using Side = OfferPool::Direction;
  const OfferPool pool({1, kFull, 2, 50});
  std::barrier start(2);
  const auto attach = [&](Side side) {
    try {
      return static_cast<bool>(pool.Attach(side));
    } catch (const std::invalid_argument&) {
      return false;
    }
  };

  bool sending = false;
  std::thread other([&] {
    start.arrive_and_wait();
    sending = attach(Side::kSend);
  });
  start.arrive_and_wait();
  const auto receiving = attach(Side::kReceive);
  other.join();
  assert(receiving != sending);
  assert(attach(Side::kSend) == sending && attach(Side::kReceive) == receiving);
}

// A reporter can never take the only slot. It must see the whole
// reservation or an idle pool. A concurrent change can hide one sample.
void Observe() {
  const OfferPool pool({1, kFull, 2, 100});
  const auto voter = Open(pool);
  std::barrier start(2);
  std::thread sample([&] {
    start.arrive_and_wait();
    for (unsigned i = 0; i < 100000; ++i) {
      if (const auto usage = pool.Usage()) {
        assert(usage->jobs <= 1 && usage->bytes == usage->jobs * kFull);
        assert(usage->peak_jobs >= usage->jobs && usage->peak_bytes == usage->peak_jobs * kFull);
        assert(!usage->waiting);
      }
    }
  });

  start.arrive_and_wait();
  for (unsigned tick = 0; tick < 10000; ++tick) {
    assert(pool.Try(voter, kImage, kPacketBytes, tick));
  }
  sample.join();
  const auto idle = pool.Usage().value();
  assert(!idle.jobs && !idle.bytes && idle.peak_jobs == 1 && idle.peak_bytes == kFull);
}

void Race() {
  // All winners keep their slots until every thread has tried. The
  // byte limit permits three packets on four workers.
  constexpr int count = 16;
  const OfferPool pool({4, 3 * kFull, 2, 50});
  std::barrier together(count);
  std::atomic<int> active = 0;
  std::vector<std::thread> voters;
  for (int i = 0; i < count; ++i) {
    voters.emplace_back([&] {
      for (uint64_t tick = 0; tick < 50; ++tick) {
        const auto owner = Open(pool);
        together.arrive_and_wait();
        const auto permit = pool.Try(owner, kImage, kPacketBytes, tick);
        if (permit) ++active;
        together.arrive_and_wait();
        assert(active > 0 && active <= 3);
        together.arrive_and_wait();
        if (permit) --active;
      }
    });
  }
  for (auto& voter : voters) voter.join();
  const auto idle = pool.Usage().value();
  assert(!active && !idle.jobs && !idle.waiting && !idle.bytes && idle.peak_bytes <= 3 * kFull);
}

}  // namespace
}  // namespace quorumkit::raft::peer

int main() {
  using namespace quorumkit::raft::peer;
  CheckLimits();
  LastCopy();
  Rotate(4);
  Rotate(16);
  Rotate(100);
  StoppedOrQuiet();
  FirstAttachment();
  Observe();
  Race();
}
