#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "records.hpp"

namespace quorumkit::paxos {
namespace {

// B has an 8 MiB checkpoint and eight later votes. A asks B to promise
// ballot four. How many bytes of the till does that change? Count what
// B writes before it replies. See Paxos Made Simple, section 2.2.
struct Notebook final : Store {
  std::string image;
  size_t written = 0;

  std::optional<std::string> Load() override { return image; }

  void Save(std::string next) override {
    written += next.size();
    image = std::move(next);
  }
};

constexpr char kFormat[] = "name/1";

// Build the starting disk once. Filling a window one order at a time
// would charge setup for 65,535 progressively larger images.
std::string Before(const Group& voter, Slot live, const Checkpoint& checkpoint) {
  Disk disk;
  disk.promised = 1;
  for (Slot i = 1; i <= live; ++i) {
    disk.accepted.emplace_hint(disk.accepted.end(), checkpoint.cut + i, Vote{1, std::string(64, 'x')});
  }

  if (!voter.checkpoint_format) {
    return EncodeImage(voter, disk);
  }
  return EncodeGeneration(voter, kFormat, 1, checkpoint, disk);
}

// Use the same three voters in both policies. The named version lists
// the three possible majorities: AB, AC and BC.
Options Majority(Peer peer) { return {"moon", peer, {3, 2, 2}}; }

FamilyOptions Named(Peer peer) { return {"moon", peer, 3, {3, 5, 6}, {3, 5, 6}}; }

// A promise replaces the old ballot. A vote adds a slot, ballot,
// entry tag and either a length and command or a read ballot.
size_t Growth(const Message& request) {
  if (request.kind == Kind::kPrepare) {
    return 0;
  }

  constexpr size_t header = 8 + 8 + 1;
  if (const auto* command = std::get_if<std::string>(&request.entry)) {
    return header + 4 + command->size();
  }
  return std::holds_alternative<Marker>(request.entry) ? header + 8 : header;
}

template <class Policy>
void Measure(benchmark::State& state, Policy policy, Message request) {
  using Clock = std::chrono::steady_clock;
  const auto live = static_cast<Slot>(state.range(0));
  const auto cut = static_cast<Slot>(state.range(1));
  const auto bytes = static_cast<size_t>(state.range(2));

  auto owner = policy(0);
  auto voter = policy(1);
  if (cut != 0) {
    owner.checkpoint_format = kFormat;
    voter.checkpoint_format = kFormat;
  }

  if (request.kind == Kind::kAccept) {
    request.slot = cut + live + 1;
  }

  const auto format = owner.checkpoint_format.value_or("");
  const auto packet = EncodeMessage(owner, request, format);
  const auto original = Before(voter, live, {cut, std::string(bytes, 's')});
  const size_t expected = original.size() + Growth(request);

  std::vector<double> nanos;
  size_t written = 0;
  size_t reply = 0;
  for (auto _ : state) {
    Notebook store;
    store.image = original;
    auto b = Driver::Reopen(voter, store);

    const auto start = Clock::now();
    const auto step = b.Receive(0, packet);
    const auto elapsed = std::chrono::duration<double>(Clock::now() - start).count();
    state.SetIterationTime(elapsed);
    nanos.push_back(elapsed * 1e9);

    if (step.outgoing.size() != 1 || step.outgoing.front().to != 0 || b.GetStatus().promised != request.ballot ||
        store.written != expected || store.written != store.image.size()) {
      throw std::logic_error("Expected one save and one reply to A");
    }

    const auto& response = step.outgoing.front().bytes;
    if (nanos.size() == 1) {
      const auto decoded = DecodeMessage(owner, 1, response, format);
      const auto kind = request.kind == Kind::kPrepare ? Kind::kPromise : Kind::kAccepted;
      if (!decoded || decoded->kind != kind || decoded->ballot != request.ballot || decoded->slot != request.slot) {
        throw std::logic_error("Expected B to promise or accept A's request");
      }
    }

    written = store.written;
    reply = response.size();
  }

  std::sort(nanos.begin(), nanos.end());
  state.counters["p50_ns"] = nanos[(nanos.size() - 1) / 2];
  state.counters["p99_ns"] = nanos[(nanos.size() * 99 - 1) / 100];
  state.counters["disk_bytes"] = written;
  state.counters["reply_bytes"] = reply;
}

void PaxosPromise(benchmark::State& state) { Measure(state, Majority, {Kind::kPrepare, 4}); }

void PaxosVote(benchmark::State& state) { Measure(state, Majority, {Kind::kAccept, 1, 0, std::string(64, 'y')}); }

void PaxosMarker(benchmark::State& state) { Measure(state, Majority, {Kind::kAccept, 1, 0, Marker{1}}); }

void PaxosNamedPromise(benchmark::State& state) { Measure(state, Named, {Kind::kPrepare, 4}); }

void PaxosNamedVote(benchmark::State& state) { Measure(state, Named, {Kind::kAccept, 1, 0, std::string(64, 'y')}); }

// Vary the number of live votes, then the cut, then the checkpoint size.
void Images(benchmark::internal::Benchmark* cases) {
  cases->Args({0, 0, 0})->Args({8, 0, 0})->Args({1024, 0, 0})->Args({kMaxSlots - 1, 0, 0});
  cases->Args({8, 8, 64})->Args({8, 1024, 64})->Args({8, 1024, kMaxStateBytes});
}

BENCHMARK(PaxosPromise)->Apply(Images)->UseManualTime();
BENCHMARK(PaxosVote)->Apply(Images)->UseManualTime();
BENCHMARK(PaxosMarker)->Args({8, 0, 0})->Args({8, 1024, kMaxStateBytes})->UseManualTime();
BENCHMARK(PaxosNamedPromise)->Args({8, 0, 0})->Args({8, 1024, 64})->UseManualTime();
BENCHMARK(PaxosNamedVote)->Args({8, 0, 0})->Args({8, 1024, 64})->UseManualTime();

}  // namespace
}  // namespace quorumkit::paxos
