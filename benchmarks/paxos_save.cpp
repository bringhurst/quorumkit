#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "log.hpp"
#include "paxos_journal.hpp"
#include "records.hpp"

namespace quorumkit::paxos {
namespace {

// B has an 8 MiB checkpoint and eight later votes. A asks B to promise
// ballot four. How many bytes of the checkpoint does that change? Count what
// B writes before it replies. See Paxos Made Simple, section 2.2.
constexpr char kFormat[] = "name/1";

// Build the starting base once so every call begins with the same log.
struct Log {
  explicit Log(const benchmark::State& state)
      : live(state.range(0)), checkpoint{static_cast<Slot>(state.range(1)), std::string(state.range(2), 's')} {}

  template <class Policy>
  auto At(Policy policy, Peer peer) const {
    auto voter = policy(peer);
    if (checkpoint.cut != 0) {
      voter.checkpoint_format = kFormat;
    }
    return voter;
  }

  std::string Image(const Group& voter, Ballot ballot, uint64_t generation) const;

  Slot live;
  Checkpoint checkpoint;
};

std::string Log::Image(const Group& voter, Ballot ballot, uint64_t generation) const {
  Disk disk;
  disk.promised = ballot;
  for (Slot i = 1; i <= live; ++i) {
    disk.accepted.emplace_hint(disk.accepted.end(), checkpoint.cut + i, Vote{ballot, std::string(64, 'x')});
  }

  return EncodeGeneration(voter, voter.Format(), generation, checkpoint, disk);
}

// Use the same three voters in both policies. The named version lists
// the three possible majorities: AB, AC and BC.
Options Majority(Peer peer) { return {"file", peer, {3, 2, 2}}; }

FamilyOptions Named(Peer peer) { return {"file", peer, 3, {3, 5, 6}, {3, 5, 6}}; }

using Clock = std::chrono::steady_clock;

// Build the starting bytes once. Time reopening separately so a cheap
// retry never pays for reading the whole disk on every iteration.
struct Samples {
  std::vector<double> nanos;
  Clock::duration recovery{};
  size_t restarts = 0;

  template <class Policy>
  Driver Reopen(const Policy& voter, CountingJournal& store) {
    const auto start = Clock::now();
    auto b = Driver::Reopen(voter, store);
    recovery += Clock::now() - start;
    ++restarts;
    return b;
  }

  void Finish(benchmark::State& state, Clock::time_point start) {
    const auto elapsed = std::chrono::duration<double>(Clock::now() - start).count();
    state.SetIterationTime(elapsed);
    nanos.push_back(elapsed * 1e9);
  }

  void Report(benchmark::State& state, size_t bytes) {
    std::sort(nanos.begin(), nanos.end());
    state.counters["p50_ns"] = nanos[(nanos.size() - 1) / 2];
    state.counters["p99_ns"] = nanos[(nanos.size() * 99 - 1) / 100];
    state.counters["reopen_bytes"] = bytes;
    state.counters["reopen_ns"] = std::chrono::duration<double, std::nano>(recovery).count() / restarts;
  }
};

// A promise for group "file" takes 99 bytes. Each vote in the batch
// shares that header and ballot. See PaxosBatch1 in batch.cpp.
size_t PromiseBytes(const Group& voter) { return 99 + voter.overhead + voter.Format().size(); }

size_t Growth(const Message& request) {
  if (request.kind == Kind::kPrepare) {
    return 0;
  }

  constexpr size_t header = 8 + 1;
  if (const auto* command = std::get_if<std::string>(&request.entry)) {
    return header + 4 + command->size();
  }
  return std::holds_alternative<Marker>(request.entry) ? header + 8 : header;
}

template <class Policy>
void Measure(benchmark::State& state, Policy policy, Message request) {
  const Log log(state);
  const auto owner = log.At(policy, 0);
  const auto voter = log.At(policy, 1);
  if (request.kind == Kind::kAccept) {
    request.slot = log.checkpoint.cut + log.live + 1;
  }

  const auto format = owner.checkpoint_format.value_or("");
  const auto packet = EncodeMessage(owner, request, format);
  const auto original = log.Image(voter, 1, 1);
  const size_t expected = PromiseBytes(voter) + Growth(request);

  Samples samples;
  size_t written = 0;
  size_t reply = 0;
  for (auto _ : state) {
    CountingJournal store(original);
    auto b = samples.Reopen(voter, store);

    const auto start = Clock::now();
    const auto step = b.Receive(0, packet);
    samples.Finish(state, start);

    if (step.outgoing.size() != 1 || step.outgoing.front().to != 0 || b.GetStatus().promised != request.ballot ||
        store.saves != 1 || store.written != expected || store.written != store.image->segment.size()) {
      throw std::logic_error("Expected one save and one reply to A");
    }

    const auto& response = step.outgoing.front().bytes;
    if (samples.nanos.size() == 1) {
      const auto decoded = DecodeMessage(owner, 1, response, format);
      const auto kind = request.kind == Kind::kPrepare ? Kind::kPromise : Kind::kAccepted;
      if (!decoded || decoded->kind != kind || decoded->ballot != request.ballot || decoded->slot != request.slot) {
        throw std::logic_error("Expected B to promise or accept A's request");
      }
    }

    written = store.written;
    reply = response.size();
  }

  samples.Report(state, original.size());
  state.counters["saves"] = 1;
  state.counters["disk_bytes"] = written;
  state.counters["reply_bytes"] = reply;
}

// A lost the reply for the last slot. Each repeat sees exactly the
// same disk. Keep B open and make sure it sends the same answer.
template <class Policy>
void Repeat(benchmark::State& state, Policy policy) {
  const Log log(state);
  const auto a = log.At(policy, 0);
  const auto voter = log.At(policy, 1);
  const auto format = voter.checkpoint_format.value_or("");
  const Slot last = log.checkpoint.cut + log.live;
  const auto packet = EncodeMessage(a, {Kind::kAccept, 1, last, std::string(64, 'x')}, format);
  const auto reply = EncodeMessage(voter, {Kind::kAccepted, 1, last}, format);

  CountingJournal store(log.Image(voter, 1, 1));

  Samples samples;
  auto b = samples.Reopen(voter, store);
  for (auto _ : state) {
    const auto start = Clock::now();
    const auto step = b.Receive(0, packet);
    samples.Finish(state, start);

    if (store.saves || step.outgoing.size() != 1 || step.outgoing[0].to != 0 || step.outgoing[0].bytes != reply) {
      throw std::logic_error("Expected the same reply without another save");
    }
  }

  samples.Report(state, store.image->base.size());
  state.counters["saves"] = store.saves;
  state.counters["disk_bytes"] = store.written;
  state.counters["reply_bytes"] = reply.size();
}

// B takes over from A. C reports no votes. B must replace every local
// vote from ballot one with a vote for the same command in ballot two.
template <class Policy>
void Replace(benchmark::State& state, Policy policy) {
  const Log log(state);
  const auto voter = log.At(policy, 1);
  const auto c = log.At(policy, 2);
  const auto promise = EncodeMessage(c, {Kind::kPromise, 2}, voter.checkpoint_format.value_or(""));

  const auto original = log.Image(voter, 1, 1);
  const auto expected = log.Image(voter, 2, 3);
  const Group group(voter);
  const size_t bytes = 2 * PromiseBytes(group) + log.live * (8 + 1 + 4 + 64);

  Samples samples;
  size_t written = 0;
  for (auto _ : state) {
    CountingJournal store(original);
    auto b = samples.Reopen(voter, store);

    const auto start = Clock::now();
    const auto prepare = b.Prepare();
    const auto accepts = b.Receive(2, promise);
    samples.Finish(state, start);

    if (prepare.outgoing.size() != 2 || accepts.outgoing.size() != 2 * std::min(log.live, kSendWindow) ||
        b.GetStatus().phase != Phase::kLeader || store.saves != 2 || store.written != bytes) {
      throw std::logic_error("Expected B to save its promise and reissue every vote");
    }

    const auto disk = journal::Log(group, store).Reopen();
    if (EncodeGeneration(group, group.Format(), disk.number, disk.checkpoint, disk.suffix) != expected) {
      throw std::logic_error("Takeover changed the recovered votes");
    }

    written = store.written;
  }

  samples.Report(state, original.size());
  state.counters["saves"] = 2;
  state.counters["disk_bytes"] = written;
}

void PaxosPromise(benchmark::State& state) { Measure(state, Majority, {Kind::kPrepare, 4}); }

void PaxosVote(benchmark::State& state) { Measure(state, Majority, {Kind::kAccept, 1, 0, std::string(64, 'y')}); }

void PaxosMarker(benchmark::State& state) { Measure(state, Majority, {Kind::kAccept, 1, 0, Marker{1}}); }

void PaxosNamedPromise(benchmark::State& state) { Measure(state, Named, {Kind::kPrepare, 4}); }

void PaxosNamedVote(benchmark::State& state) { Measure(state, Named, {Kind::kAccept, 1, 0, std::string(64, 'y')}); }

void PaxosRepeat(benchmark::State& state) { Repeat(state, Majority); }

void PaxosNamedRepeat(benchmark::State& state) { Repeat(state, Named); }

void PaxosReplace(benchmark::State& state) { Replace(state, Majority); }

void PaxosNamedReplace(benchmark::State& state) { Replace(state, Named); }

// Reopening an 8 MiB base can take thousands of times as long as the
// vote. Calibrating on the vote alone would spend hours reopening it.
void Sample(benchmark::internal::Benchmark* cases) { cases->Iterations(100)->UseManualTime(); }

// Vary the number of live votes, then the cut, then the checkpoint size.
void Images(benchmark::internal::Benchmark* cases) {
  cases->Args({0, 0, 0})->Args({8, 0, 0})->Args({1024, 0, 0})->Args({kMaxSlots - 1, 0, 0});
  cases->Args({8, 8, 64})->Args({8, 1024, 64})->Args({8, 1024, kMaxStateBytes});
}

BENCHMARK(PaxosPromise)->Apply(Images)->Apply(Sample);
BENCHMARK(PaxosVote)->Apply(Images)->Apply(Sample);
BENCHMARK(PaxosMarker)->Args({8, 0, 0})->Args({8, 1024, kMaxStateBytes})->Apply(Sample);
BENCHMARK(PaxosNamedPromise)->Args({8, 0, 0})->Args({8, 1024, 64})->Apply(Sample);
BENCHMARK(PaxosNamedVote)->Args({8, 0, 0})->Args({8, 1024, 64})->Apply(Sample);
BENCHMARK(PaxosRepeat)->Args({8, 0, 0})->Args({8, 1024, kMaxStateBytes})->Apply(Sample);
BENCHMARK(PaxosNamedRepeat)->Args({8, 0, 0})->Args({8, 1024, 64})->Apply(Sample);
BENCHMARK(PaxosReplace)->Args({8, 0, 0})->Args({kMaxSlots, 0, 0})->Args({8, 1024, kMaxStateBytes})->Apply(Sample);
BENCHMARK(PaxosNamedReplace)->Args({8, 0, 0})->Args({8, 1024, 64})->Apply(Sample);

}  // namespace
}  // namespace quorumkit::paxos
