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

// Keep eight live orders after either 8 or 1,024 sales. The third run
// pads the last name until a takeover needs two checkpoint pages.
struct Log {
  Slot live;
  Slot cut = 0;
  size_t state_bytes = 0;

  Options At(Peer peer) const {
    Options options{"moon", peer, kQuorum};
    if (state_bytes != 0) {
      options.checkpoint_format = "name/1";
    }
    return options;
  }
};

Log Full(const benchmark::State& state) { return {static_cast<Slot>(state.range(0))}; }

Log Window(const benchmark::State& state) {
  return {8, static_cast<Slot>(state.range(0)), static_cast<size_t>(state.range(1))};
}

struct Shop {
  Disk a;
  Disk b;
  Driver leader;
  Driver voter;
  std::string last;

  explicit Shop(Log log) : leader(Driver::Create(log.At(0), a)), voter(Driver::Create(log.At(1), b)) {
    const Slot count = log.cut + log.live;
    const auto promise = voter.Receive(0, To(leader.Prepare(), 1));
    (void)leader.Receive(1, To(promise, 0));

    for (Slot slot = 1; slot <= count; ++slot) {
      last = To(leader.Submit(std::string(64, 'x')), 1);
      const auto ack = voter.Receive(0, last);
      if (slot == count) {
        break;
      }

      const auto decision = leader.Receive(1, To(ack, 0));
      if (slot <= log.cut) {
        (void)voter.Receive(0, To(decision, 1));
      }
      if (slot == log.cut) {
        const Checkpoint copy{slot, std::string(log.state_bytes, 'x')};
        leader.SaveCheckpoint(copy);
        voter.SaveCheckpoint(copy);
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

void Retry(benchmark::State& state, Log log) {
  Shop shop(log);
  for (auto _ : state) {
    auto step = shop.leader.Retry();
    benchmark::DoNotOptimize(step);
  }

  const auto retry = shop.leader.Retry();
  state.counters["packets"] = retry.outgoing.size();
  state.counters["wire_bytes"] = Bytes(retry);
}

// A heard back about every decision except a gap at C. Put that gap
// in the middle of the log and time a complete pass over missing slots.
void PaxosMissing(benchmark::State& state) {
  const auto orders = static_cast<Slot>(state.range(0));
  const auto missing = static_cast<Slot>(state.range(1));
  const auto before = (orders - missing) / 2;
  Disk first, second, third;
  auto a = Driver::Create({"moon", 0, kQuorum}, first);
  auto b = Driver::Create({"moon", 1, kQuorum}, second);
  auto c = Driver::Create({"moon", 2, kQuorum}, third);
  const auto promise = b.Receive(0, To(a.Prepare(), 1));
  (void)a.Receive(1, To(promise, 0));

  for (Slot slot = 1; slot <= orders; ++slot) {
    const auto order = a.Submit(std::string(64, 'x'));
    const auto vote = b.Receive(0, To(order, 1));
    const auto sale = a.Receive(1, To(vote, 0));
    (void)a.Receive(1, To(b.Receive(0, To(sale, 1)), 0));
    if (slot <= before || slot > before + missing) {
      (void)a.Receive(2, To(c.Receive(0, To(sale, 2)), 0));
    }
  }

  for (auto _ : state) {
    bool more;
    do {
      auto step = a.Retry();
      more = step.more;
      benchmark::DoNotOptimize(step);
    } while (more);
  }

  size_t packets = 0;
  size_t bytes = 0;
  size_t batches = 0;
  for (;;) {
    const auto step = a.Retry();
    ++batches;
    packets += step.outgoing.size();
    bytes += Bytes(step);
    if (!step.more) {
      break;
    }
  }
  if (packets != missing) {
    throw std::runtime_error("Retry missed the gap");
  }
  state.counters["packets"] = packets;
  state.counters["wire_bytes"] = bytes;
  state.counters["batches"] = batches;
}

void Idle(benchmark::State& state, Log log) {
  Shop shop(log);
  for (auto _ : state) {
    auto step = shop.voter.Retry();
    benchmark::DoNotOptimize(step);
  }
}

// Repeat the accept whose reply got lost. How much does B rewrite?
void Duplicate(benchmark::State& state, Log log) {
  Shop shop(log);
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
void Takeover(benchmark::State& state, Log log) {
  using Clock = std::chrono::steady_clock;
  const auto image = Shop(log).b.image;
  size_t disk_bytes = 0;
  size_t wire_bytes = 0;
  size_t packets = 0;

  for (auto _ : state) {
    Disk b, c;
    b.image = image;
    auto voter = Driver::Reopen(log.At(1), b);
    auto next = Driver::Create(log.At(2), c);
    c.written = 0;

    const auto start = Clock::now();
    const auto prepare = next.Prepare();
    const auto report = voter.Receive(2, To(prepare, 1));
    auto recovered = next.Receive(1, To(report, 2));
    size_t transfer = 0;
    size_t pages = 0;
    while (next.GetStatus().phase == Phase::kPreparing) {
      if (pages == 2) {
        throw std::runtime_error("Unexpected third page");
      }
      const auto page = voter.Receive(2, To(recovered, 1));
      transfer += Bytes(recovered) + Bytes(page);
      recovered = next.Receive(1, To(page, 2));
      ++pages;
    }
    state.SetIterationTime(std::chrono::duration<double>(Clock::now() - start).count());

    if (next.GetStatus().phase != Phase::kLeader || c.image->size() != image->size() || recovered.outgoing.empty()) {
      throw std::runtime_error("Missing takeover votes");
    }
    if (log.cut && (!recovered.restored || recovered.restored->cut != log.cut ||
                    recovered.restored->state != std::string(log.state_bytes, 'x'))) {
      throw std::runtime_error("Missing checkpoint");
    }
    disk_bytes = b.written + c.written;
    wire_bytes = Bytes(prepare) + Bytes(report) + transfer + Bytes(recovered);
    packets = prepare.outgoing.size() + report.outgoing.size() + 2 * pages + recovered.outgoing.size();
  }

  state.counters["disk_bytes"] = disk_bytes;
  state.counters["wire_bytes"] = wire_bytes;
  state.counters["packets"] = packets;
}

// Use a single voter so we can repeat publication without running a
// network. Close the first sale and keep the second vote on disk. The
// host has already encoded the first name when the clock starts.
void PaxosPublish(benchmark::State& state) {
  using Clock = std::chrono::steady_clock;
  const auto bytes = static_cast<size_t>(state.range(0));
  size_t written = 0;
  for (auto _ : state) {
    Disk disk;
    auto seller = Driver::Create({"moon", 0, {1, 1, 1}, "name/1"}, disk);
    (void)seller.Prepare();
    (void)seller.Submit(std::string(64, 'x'));
    (void)seller.Submit(std::string(64, 'y'));
    Checkpoint copy{1, std::string(bytes, 'x')};
    disk.written = 0;

    const auto start = Clock::now();
    seller.SaveCheckpoint(std::move(copy));
    state.SetIterationTime(std::chrono::duration<double>(Clock::now() - start).count());
    written = disk.written;
  }
  state.counters["disk_bytes"] = written;
}

void PaxosRetry(benchmark::State& state) { Retry(state, Full(state)); }
void PaxosIdle(benchmark::State& state) { Idle(state, Full(state)); }
void PaxosDuplicate(benchmark::State& state) { Duplicate(state, Full(state)); }
void PaxosTakeover(benchmark::State& state) { Takeover(state, Full(state)); }

BENCHMARK(PaxosRetry)->Arg(8)->Arg(256)->Arg(1024);
BENCHMARK(PaxosMissing)->Args({8, 1})->Args({1024, 0})->Args({1024, 1})->Args({1024, 3})->Args({1024, 257});
BENCHMARK(PaxosIdle)->Arg(8)->Arg(1024);
BENCHMARK(PaxosDuplicate)->Arg(8)->Arg(256)->Arg(1024);
BENCHMARK(PaxosTakeover)->Arg(8)->Arg(256)->Arg(1024)->UseManualTime();

void PaxosWindowRetry(benchmark::State& state) { Retry(state, Window(state)); }
void PaxosWindowIdle(benchmark::State& state) { Idle(state, Window(state)); }
void PaxosWindowDuplicate(benchmark::State& state) { Duplicate(state, Window(state)); }
void PaxosWindowTakeover(benchmark::State& state) { Takeover(state, Window(state)); }

void Windows(benchmark::internal::Benchmark* cases) { cases->Args({8, 64})->Args({1024, 64})->Args({1024, 65537}); }

BENCHMARK(PaxosWindowRetry)->Apply(Windows);
BENCHMARK(PaxosWindowIdle)->Apply(Windows);
BENCHMARK(PaxosWindowDuplicate)->Apply(Windows);
BENCHMARK(PaxosWindowTakeover)->Apply(Windows)->UseManualTime();
BENCHMARK(PaxosPublish)->Arg(64)->Arg(65537)->UseManualTime();

}  // namespace
}  // namespace quorumkit::paxos
