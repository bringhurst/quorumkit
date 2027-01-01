// How long does A suspect a live peer after losing one reply? B can
// refute the suspicion on the next ping. C goes silent for the whole
// grace period. Run the same five probes as the membership list grows.
#include "quorumkit/swim.hpp"

#include <benchmark/benchmark.h>

#include <cstdint>
#include <stdexcept>
#include <vector>

namespace quorumkit::swim {
namespace {

constexpr Node kA = 0;
constexpr Node kB = 1;
constexpr Node kC = 2;
constexpr uint64_t kPeriod = 10;
constexpr uint64_t kGrace = 20;
constexpr uint64_t kProbes = 5;

std::vector<Report> Peers(Node self, Node count) {
  std::vector<Report> peers;
  for (Node id = 0; id <= count; ++id) {
    if (id != self) {
      peers.push_back({id, 0, Health::kAlive});
    }
  }
  return peers;
}

struct Cost {
  uint64_t packets = 0;
  uint64_t bytes = 0;
  uint64_t wakeups = 0;
  uint64_t false_suspicions = 0;
  uint64_t detection = 0;

  bool operator==(const Cost&) const = default;

  // A lost packet still spends one copy of every report on it.
  const std::vector<uint8_t>& Send(const Step& step, Node to) {
    if (step.outgoing.size() != 1 || step.outgoing.front().to != to) {
      throw std::logic_error("Wrong SWIM destination");
    }

    const auto& data = step.outgoing.front().bytes;
    ++packets;
    bytes += data.size();
    return data;
  }

  Step Wake(Detector& a, const Step& step, TimerKind kind, uint64_t due) {
    const auto& token = step.timers.at(0);
    if (step.timers.size() != 1 || token.kind() != kind || token.due() != due) {
      throw std::logic_error("Wrong SWIM timer");
    }

    ++wakeups;
    auto next = a.Timeout(due, token);
    if (!next.outgoing.empty()) {
      throw std::logic_error("No helpers in this sample");
    }
    return next;
  }
};

// The clock counts milliseconds. With no helpers, A wakes at the end
// of the direct wait and again at the deadline. See SWIM §§3.1 and 4.2.
Step Miss(Detector& a, const Step& ping, Node subject, uint64_t start, Cost& cost) {
  const auto ask = cost.Wake(a, ping, TimerKind::kAsk, start + 3);
  const auto miss = cost.Wake(a, ask, TimerKind::kDeadline, start + kPeriod);
  const auto& result = miss.result.value();
  if (result.outcome != Outcome::kMissed || result.subject != subject ||
      miss.changes.at(0).report() != Report{subject, result.incarnation, Health::kSuspect}) {
    throw std::logic_error("A missed the probe without suspecting its subject");
  }
  return miss;
}

Cost Round(Detector& a, Detector& b, Node churn, uint64_t generation) {
  const auto start = (generation - 1) * 80;
  Cost cost;

  // Discovery brings C back with a higher incarnation. Give A fresh
  // news about the same neighbors each round, in subject order.
  for (Node id = kC; id <= kC + churn; ++id) {
    const auto update = a.Notice(start, {id, generation, Health::kAlive});
    if (update.changes.size() != 1) {
      throw std::logic_error("Missing SWIM update");
    }
  }

  for (uint64_t i = 0; i < 4; ++i) {
    const auto now = start + i * kPeriod;
    const auto ping = a.Probe(now, kB);
    const auto ack = b.Receive(now + 1, kA, cost.Send(ping, kB));
    const auto& bytes = cost.Send(ack, kA);
    if (i == 2) {
      // B answered. Lose that reply. Its next ping must carry A's
      // suspicion and the next reply must cancel the alarm at A.
      (void)Miss(a, ping, kB, now, cost);
      ++cost.false_suspicions;
      continue;
    }

    const auto reply = a.Receive(now + 2, kB, bytes);
    if (reply.result.value().outcome != Outcome::kDirect || !reply.timers.empty()) {
      throw std::logic_error("B failed to answer the direct probe");
    }
    if (i == 3 && reply.changes.at(0).report() != Report{kB, generation, Health::kAlive}) {
      throw std::logic_error("B did not refute the suspicion");
    }
  }

  // Stop C just before its turn. Count the whole time from the first
  // lost ping through the local decision to mark C dead.
  const auto stopped = start + 4 * kPeriod;
  const auto ping = a.Probe(stopped, kC);
  cost.Send(ping, kC);
  const auto miss = Miss(a, ping, kC, stopped, cost);
  const auto dead = cost.Wake(a, miss, TimerKind::kExpire, stopped + kPeriod + kGrace);
  if (dead.changes.at(0).report() != Report{kC, generation, Health::kDead} || !dead.timers.empty()) {
    throw std::logic_error("C's suspicion did not expire");
  }
  cost.detection = dead.changes.at(0).observed_at() - stopped;
  return cost;
}

void SwimProbe(benchmark::State& state) {
  const auto count = static_cast<Node>(state.range(0));
  const auto churn = static_cast<Node>(state.range(1));
  Detector a({kA, 1, 3, kPeriod, kGrace, 1, 8}, Peers(kA, count), 0);
  Detector b({kB, 2, 3, kPeriod, kGrace, 1, 8}, Peers(kB, count), 0);

  // Send the join reports before counting a steady round. The byte
  // count includes gossip in each direction and the dropped reply.
  (void)Round(a, b, churn, 1);
  const auto expected = Round(a, b, churn, 2);

  // A and B both send C's return and each neighbor update. B's false
  // suspicion costs three reports: the suspicion, B's reply and A's
  // copy of that reply on the ping to C. Each report takes 17 bytes.
  const auto reports = 2 * (1 + churn) + 3;
  if (expected.packets != 9 || expected.bytes != 9 * 55 + 17 * reports || expected.wakeups != 5 ||
      expected.false_suspicions != 1 || expected.detection != 30) {
    throw std::logic_error("Unexpected SWIM work");
  }

  uint64_t generation = 2;
  for (auto _ : state) {
    if (Round(a, b, churn, ++generation) != expected) {
      throw std::logic_error("SWIM changed the cost of a repeated schedule");
    }
  }

  state.counters["bytes_per_probe"] = static_cast<double>(expected.bytes) / kProbes;
  state.counters["wakeups_per_probe"] = static_cast<double>(expected.wakeups) / kProbes;
  state.counters["false_suspicions"] = expected.false_suspicions;
  state.counters["detection_ms"] = expected.detection;
}

BENCHMARK(SwimProbe)->Args({4, 0})->Args({4, 2})->Args({64, 0})->Args({64, 16})->Args({512, 0})->Args({512, 16});

}  // namespace
}  // namespace quorumkit::swim
