#include <benchmark/benchmark.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <deque>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "paxos_journal.hpp"
#include "quorumkit/paxos/driver.hpp"
#include "quorumkit/paxos/fast/drawing.hpp"

namespace quorumkit::paxos {
namespace {

// Can a split still save a trip? Let B hear Bob first and give Alice the
// other four votes. Then unplug E. Try every arrival order at five desks.
// See Fast Paxos, sections 3.1 to 3.3, for the two rounds we time here.
constexpr unsigned kVoters = 5;
constexpr unsigned kOrders = 1u << kVoters;
// The captions stand for Steve and Shirley. Keep both at 64 bytes so a
// change of winner cannot change the packet counts or lengths.
const std::array kNames{std::string(64, 'A'), std::string(64, 'B')};

enum class Work { kSolo, kRace, kOffline, kLost, kOccasional };

struct Disk final : Store {
  std::optional<std::string> image;
  size_t saves = 0;
  size_t written = 0;

  std::optional<std::string> Load() override { return image; }

  void Save(std::string bytes) override {
    ++saves;
    written += bytes.size();
    image = std::move(bytes);
  }
};

struct Cost {
  size_t requests = 0;
  size_t packets = 0;
  size_t wire_bytes = 0;
  size_t peak = 0;
  size_t saves = 0;
  size_t disk_bytes = 0;
  bool split = false;
  bool recovered = false;
  int decision = 0;
};

struct Message {
  int tick;
  Peer sender;
  Packet packet;
};

// One tick per hop. Give A a prepared group in both cases. Each
// iteration starts with fresh disks and finishes with empty queues.
template <class Voter>
class CaptionRace {
 public:
  CaptionRace() {
    for (Peer peer = 0; peer < kVoters; ++peer) {
      if constexpr (kFast) {
        desks_.push_back(fast::Drawing::Create({"book", peer, {5, 3, 3, 4}}, disks_[peer]));
      } else {
        desks_.push_back(Driver::Create({"book", peer, {5, 3, 3}}, disks_[peer]));
      }
    }

    if constexpr (kFast) {
      Send(0, desks_[0].OpenFast());
    } else {
      Send(0, desks_[0].Prepare());
    }
    Drain();

    for (auto& disk : disks_) {
      disk.saves = 0;
      disk.written = 0;
    }
    cost_ = {};
  }

  Cost Draw(Work work, unsigned order) {
    const bool race = work == Work::kRace || work == Work::kOffline;
    online_ = work == Work::kOffline ? 4 : kVoters;
    lose_replies_ = work == Work::kLost;
    tick_ = 1;

    // Bit p says Bob reached p first. Classic sends both proposals to A,
    // where the first one gets the only slot in this drawing.
    cost_.requests = (race ? 2 : 1) * (kFast ? kVoters : 1);
    if constexpr (kFast) {
      for (Peer peer = 0; peer < online_; ++peer) {
        const unsigned first = (order >> peer) & 1;
        auto vote = desks_[peer].Propose(1, kNames[first]);
        if (vote.outgoing.size() != kVoters - 1) {
          throw std::logic_error("Missing fast vote");
        }
        cost_.split |= first != (order & 1);
        Send(peer, std::move(vote));

        if (race) {
          Send(peer, desks_[peer].Propose(1, kNames[1 - first]));
        }
      }
    } else {
      Send(0, desks_[0].Submit(kNames[order & 1]));
    }
    Drain();

    // A may have missed a decision. Start a full prepare at tick four.
    if (!cost_.decision) {
      cost_.recovered = true;
      lose_replies_ = false;
      tick_ = 4;
      if constexpr (kFast) {
        Send(0, desks_[0].Recover(kNames[order & 1]));
      } else {
        Send(0, desks_[0].Prepare());
      }
      Drain();
    }

    for (const auto& disk : disks_) {
      cost_.saves += disk.saves;
      cost_.disk_bytes += disk.written;
    }
    Check(work, order);
    return cost_;
  }

 private:
  static constexpr bool kFast = std::is_same_v<Voter, fast::Drawing>;

  template <class Result>
  void Send(Peer from, Result step) {
    for (const auto& result : step.ready) {
      if (result.slot != 1 || !result.command || learned_[from] || (winner_ && *winner_ != *result.command)) {
        throw std::logic_error("Unexpected drawing result");
      }

      winner_ = result.command;
      learned_[from] = true;
      if (from == 0) {
        cost_.decision = tick_;
      }
    }

    for (auto& packet : step.outgoing) {
      ++cost_.packets;
      cost_.wire_bytes += packet.bytes.size();
      if (packet.to < online_ && !(lose_replies_ && packet.to == 0)) {
        queue_.push_back({tick_ + 1, from, std::move(packet)});
      }
    }
    cost_.peak = std::max(cost_.peak, queue_.size());
  }

  void Drain() {
    while (!queue_.empty()) {
      auto message = std::move(queue_.front());
      queue_.pop_front();
      tick_ = message.tick;
      if (tick_ > 10) {
        throw std::logic_error("Drawing did not drain");
      }

      const auto to = message.packet.to;
      Send(to, desks_[to].Receive(message.sender, message.packet.bytes));
    }
  }

  // A's classic proposal wins. Fast recovery hears from ABC first.
  // Two matching replies there could make four with D and E.
  void Check(Work work, unsigned order) const {
    const unsigned bob_votes = std::popcount(order & ((1u << online_) - 1));
    const bool collision = kFast && bob_votes < 4 && online_ - bob_votes < 4;
    const bool recover = collision || work == Work::kLost;
    const int first = kFast ? 2 : 3;
    const unsigned winner = kFast ? std::popcount(order & 7u) >= 2 : order & 1;
    const auto learned = std::count(learned_.begin(), learned_.end(), true);

    if (cost_.recovered != recover || cost_.decision != (recover ? 8 : first) || winner_ != kNames[winner] ||
        learned != online_) {
      throw std::logic_error("Wrong winner or recovery path");
    }
  }

  std::array<std::conditional_t<kFast, Disk, CountingJournal>, kVoters> disks_;
  std::vector<Voter> desks_;
  std::deque<Message> queue_;
  std::array<bool, kVoters> learned_{};
  std::optional<std::string> winner_;
  Cost cost_;
  int tick_ = 0;
  unsigned online_ = kVoters;
  bool lose_replies_ = false;
};

// Bob joins every 32nd drawing. Give him every arrival order once so
// we can see a recovery in the tail even on a quiet day.
unsigned Drawings(Work work) {
  if (work == Work::kOccasional) {
    return 32 * kOrders;
  }
  return work == Work::kSolo || work == Work::kLost ? 1 : kOrders;
}

// Keep whole sets of arrival orders. Report the nearest rank for each
// percentile. The wall clock includes delivery after A learns the result.
template <class Voter>
void Measure(benchmark::State& state, Work work) {
  using Clock = std::chrono::steady_clock;
  std::vector<int> ticks;
  std::vector<double> nanos;
  const auto count = Drawings(work);
  while (state.KeepRunningBatch(count)) {
    for (unsigned i = 0; i < count; ++i) {
      Work drawing = work;
      unsigned order = i;
      if (work == Work::kOccasional) {
        drawing = i % 32 == 31 ? Work::kRace : Work::kSolo;
        order = drawing == Work::kRace ? i / 32 : 0;
      }

      CaptionRace<Voter> race;
      const auto start = Clock::now();
      const auto cost = race.Draw(drawing, order);
      const auto elapsed = std::chrono::duration<double>(Clock::now() - start).count();

      state.SetIterationTime(elapsed);
      nanos.push_back(elapsed * 1e9);
      ticks.push_back(cost.decision);

      state.counters["client_copies"] += cost.requests;
      state.counters["packets"] += cost.packets;
      state.counters["wire_bytes"] += cost.wire_bytes;
      state.counters["peak_packets"] += cost.peak;
      state.counters["saves"] += cost.saves;
      state.counters["disk_bytes"] += cost.disk_bytes;
      state.counters["split_rate"] += cost.split;
      state.counters["fast_rate"] += cost.decision == 2;
      state.counters["recovery_rate"] += cost.recovered;
    }
  }

  for (auto& [name, total] : state.counters) {
    total /= state.iterations();
  }

  std::sort(ticks.begin(), ticks.end());
  std::sort(nanos.begin(), nanos.end());
  const auto median = (ticks.size() - 1) / 2;
  const auto tail = (ticks.size() * 99 - 1) / 100;
  state.counters["p50_ticks"] = ticks[median];
  state.counters["p99_ticks"] = ticks[tail];
  state.counters["p50_ns"] = nanos[median];
  state.counters["p99_ns"] = nanos[tail];
}

void PaxosFast(benchmark::State& state, Work work) { Measure<fast::Drawing>(state, work); }
void PaxosClassic(benchmark::State& state, Work work) { Measure<Driver>(state, work); }

BENCHMARK_CAPTURE(PaxosFast, Solo, Work::kSolo)->UseManualTime();
BENCHMARK_CAPTURE(PaxosClassic, Solo, Work::kSolo)->UseManualTime();
BENCHMARK_CAPTURE(PaxosFast, Occasional, Work::kOccasional)->UseManualTime();
BENCHMARK_CAPTURE(PaxosClassic, Occasional, Work::kOccasional)->UseManualTime();
BENCHMARK_CAPTURE(PaxosFast, Race, Work::kRace)->UseManualTime();
BENCHMARK_CAPTURE(PaxosClassic, Race, Work::kRace)->UseManualTime();
BENCHMARK_CAPTURE(PaxosFast, Offline, Work::kOffline)->UseManualTime();
BENCHMARK_CAPTURE(PaxosClassic, Offline, Work::kOffline)->UseManualTime();
BENCHMARK_CAPTURE(PaxosFast, Lost, Work::kLost)->UseManualTime();
BENCHMARK_CAPTURE(PaxosClassic, Lost, Work::kLost)->UseManualTime();

}  // namespace
}  // namespace quorumkit::paxos
