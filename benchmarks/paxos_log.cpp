#include <benchmark/benchmark.h>

#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos {
namespace {

// A is missing one reply. Does the price of a retry depend on how many
// orders have already finished? Give A and B the same votes. Deliver
// every acknowledgment except the last. Keep C offline until takeover.
const std::string& To(const Step& step, Peer destination) {
  for (const auto& packet : step.outgoing) {
    if (packet.to == destination) {
      return packet.bytes;
    }
  }
  throw std::runtime_error("Missing Paxos packet");
}

struct Disk final : Store {
  std::optional<std::string> image;
  size_t written = 0;

  std::optional<std::string> Load() override { return image; }
  void Save(std::string bytes) override {
    written += bytes.size();
    image = std::move(bytes);
  }
};

constexpr quorumkit_paxos_configuration kQuorum{3, 2, 2};

struct Shop {
  Disk a;
  Disk b;
  Driver leader = Driver::Create({"moon", 0, kQuorum}, a);
  Driver voter = Driver::Create({"moon", 1, kQuorum}, b);
  std::string last;

  explicit Shop(Slot count) {
    const auto promise = voter.Receive(0, To(leader.Prepare(), 1));
    (void)leader.Receive(1, To(promise, 0));

    for (Slot slot = 1; slot <= count; ++slot) {
      last = To(leader.Submit(std::string(64, 'x')), 1);
      const auto ack = voter.Receive(0, last);
      if (slot != count) {
        (void)leader.Receive(1, To(ack, 0));
      }
    }

    if (leader.GetStatus().delivered != count - 1 || !a.image || !b.image) {
      throw std::runtime_error("Expected one outstanding order");
    }
  }
};

size_t Bytes(const Step& step) {
  size_t bytes = 0;
  for (const auto& packet : step.outgoing) {
    bytes += packet.bytes.size();
  }
  return bytes;
}

void PaxosRetry(benchmark::State& state) {
  Shop shop(state.range(0));
  for (auto _ : state) {
    auto step = shop.leader.Retry();
    benchmark::DoNotOptimize(step);
  }

  const auto retry = shop.leader.Retry();
  state.counters["packets"] = retry.outgoing.size();
  state.counters["wire_bytes"] = Bytes(retry);
}

void PaxosIdle(benchmark::State& state) {
  Shop shop(state.range(0));
  for (auto _ : state) {
    auto step = shop.voter.Retry();
    benchmark::DoNotOptimize(step);
  }
}

// Repeat the accept whose reply got lost. How much does B rewrite?
void PaxosDuplicate(benchmark::State& state) {
  Shop shop(state.range(0));
  shop.b.written = 0;
  for (auto _ : state) {
    auto step = shop.voter.Receive(0, shop.last);
    benchmark::DoNotOptimize(step);
  }

  state.counters["disk_bytes"] = static_cast<double>(shop.b.written) / state.iterations();
  state.counters["wire_bytes"] = Bytes(shop.voter.Receive(0, shop.last));
}

// Start the clock at C's prepare. Stop when C has saved the recovered
// votes and can send accepts. The next exchange chooses those orders.
void PaxosTakeover(benchmark::State& state) {
  using Clock = std::chrono::steady_clock;
  const auto count = static_cast<Slot>(state.range(0));
  const auto image = Shop(count).b.image;
  size_t disk_bytes = 0;
  size_t wire_bytes = 0;

  for (auto _ : state) {
    Disk b, c;
    b.image = image;
    auto voter = Driver::Reopen({"moon", 1, kQuorum}, b);
    auto next = Driver::Create({"moon", 2, kQuorum}, c);
    c.written = 0;

    const auto start = Clock::now();
    const auto prepare = next.Prepare();
    const auto report = voter.Receive(2, To(prepare, 1));
    const auto recovered = next.Receive(1, To(report, 2));
    state.SetIterationTime(std::chrono::duration<double>(Clock::now() - start).count());

    if (next.GetStatus().phase != Phase::kLeader || c.image->size() != image->size() || recovered.outgoing.empty()) {
      throw std::runtime_error("Missing takeover votes");
    }
    disk_bytes = b.written + c.written;
    wire_bytes = Bytes(prepare) + Bytes(report) + Bytes(recovered);
  }

  state.counters["disk_bytes"] = disk_bytes;
  state.counters["wire_bytes"] = wire_bytes;
}

BENCHMARK(PaxosRetry)->Arg(8)->Arg(256)->Arg(1024);
BENCHMARK(PaxosIdle)->Arg(8)->Arg(1024);
BENCHMARK(PaxosDuplicate)->Arg(8)->Arg(256)->Arg(1024);
BENCHMARK(PaxosTakeover)->Arg(8)->Arg(256)->Arg(1024)->UseManualTime();

}  // namespace
}  // namespace quorumkit::paxos
