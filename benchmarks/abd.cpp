#include <benchmark/benchmark.h>

#include <array>
#include <bitset>
#include <chrono>
#include <cstddef>
#include <deque>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "quorumkit/abd/register.hpp"

namespace quorumkit::abd {
namespace {

// Four other writers join the line ahead of E. Does E pay for another
// exchange or just a longer wait? Give each of the five doors one turn
// per tick. A packet takes one tick to reach the back of a door's queue.
constexpr Peer kDoors = 5;
constexpr Peer kLast = kDoors - 1;
enum class Call { kRead, kSingleWrite, kMultiWrite, kIsolated };

struct Cost {
  size_t packets = 0;
  size_t wire_bytes = 0;
  size_t saves = 0;
  size_t disk_bytes = 0;
  size_t ticks = 0;
  size_t timeouts = 0;
};

struct Disk final : Store {
  std::optional<Image> current;
  size_t saves = 0;
  size_t bytes = 0;

  std::optional<Image> Load() override { return current; }

  void Save(Image image) override {
    ++saves;
    bytes += image.bytes.size();
    current = std::move(image);
  }
};

struct Message {
  size_t arrival;
  Peer caller;
  Peer from;
  std::string bytes;
};

class Boards {
 public:
  explicit Boards(Call call) : call_(call) {
    const auto writer = call == Call::kSingleWrite ? std::optional{kLast} : std::nullopt;
    for (Peer peer = 0; peer < kDoors; ++peer) {
      doors_.push_back(Register::Create({"sign", peer, kDoors, writer, "Gale"}, disks_[peer]));
    }
  }

  Cost Run(Peer callers) {
    for (Peer peer = kDoors - callers; peer < kDoors; ++peer) {
      Event(peer, peer, [&](Register& door) {
        if (peer == kLast && call_ == Call::kRead) {
          return door.BeginRead();
        }
        return door.BeginWrite(std::string(64, static_cast<char>('A' + peer)));
      });
    }

    if (call_ == Call::kIsolated) {
      // Drop every outgoing query. Stop waiting after the third attempt.
      for (tick_ = 4; tick_ < 12; tick_ += 4) {
        Event(kLast, kLast, [](Register& door) { return door.Retry(); });
      }
      if (completed_.any() || doors_[kLast].GetStatus().pending != Request{kLast, 1}) {
        throw std::runtime_error("Isolated writer lost its request");
      }
      cost_.timeouts = 1;
      return cost_;
    }

    // Two exchanges, each with one request and one reply per other door.
    constexpr size_t kMaxPackets = 4 * kDoors * (kDoors - 1);
    while (in_flight_ != 0) {
      if (++tick_ > kMaxPackets) {
        throw std::runtime_error("Register round did not drain");
      }

      for (Peer peer = 0; peer < kDoors; ++peer) {
        auto& queue = inbox_[peer];
        if (queue.empty() || queue.front().arrival > tick_) {
          continue;
        }

        const auto message = std::move(queue.front());
        queue.pop_front();
        --in_flight_;
        Event(message.caller, peer, [&](Register& door) { return door.Receive(message.from, message.bytes); });
      }
    }

    if (completed_.count() != callers || cost_.ticks == 0) {
      throw std::runtime_error("Missing register result");
    }
    return cost_;
  }

 private:
  // Charge the operation that caused this event, even if the server
  // processes a late copy after E already received a majority of replies.
  template <class Action>
  void Event(Peer caller, Peer peer, Action action) {
    const auto& disk = disks_[peer];
    const auto bytes = disk.bytes;
    const auto saves = disk.saves;
    auto step = action(doors_[peer]);
    if (caller == kLast) {
      cost_.disk_bytes += disk.bytes - bytes;
      cost_.saves += disk.saves - saves;
    }

    if (step.completed) {
      const bool read = caller == kLast && call_ == Call::kRead;
      const auto id = std::visit([](const auto& result) { return result.request; }, *step.completed);
      if (caller != peer || completed_.test(caller) || id != Request{caller, 1} ||
          read != std::holds_alternative<ReadResult>(*step.completed)) {
        throw std::runtime_error("Wrong register result");
      }

      completed_.set(caller);
      if (caller == kLast) {
        cost_.ticks = tick_;
      }
    }

    for (auto& packet : step.outgoing) {
      if (caller == kLast) {
        ++cost_.packets;
        cost_.wire_bytes += packet.bytes.size();
      }
      if (call_ != Call::kIsolated) {
        inbox_[packet.to].push_back({tick_ + 1, caller, peer, std::move(packet.bytes)});
        ++in_flight_;
      }
    }
  }

  const Call call_;
  std::array<Disk, kDoors> disks_;
  std::vector<Register> doors_;
  std::array<std::deque<Message>, kDoors> inbox_;
  size_t tick_ = 0;
  size_t in_flight_ = 0;
  std::bitset<kDoors> completed_;
  Cost cost_;
};

void Measure(benchmark::State& state, Call call) {
  using Clock = std::chrono::steady_clock;
  const auto callers = static_cast<Peer>(state.range(0));
  Cost cost;
  for (auto _ : state) {
    Boards boards(call);
    const auto start = Clock::now();
    cost = boards.Run(callers);
    state.SetIterationTime(std::chrono::duration<double>(Clock::now() - start).count());
  }

  state.counters["packets"] = cost.packets;
  state.counters["wire_bytes"] = cost.wire_bytes;
  state.counters["saves"] = cost.saves;
  state.counters["disk_bytes"] = cost.disk_bytes;
  state.counters["timeouts"] = cost.timeouts;
  if (cost.timeouts == 0) {
    state.counters["completion_ticks"] = cost.ticks;
  }
}

// A has saved a write when B asks for the latest name. A loses power
// before either neighbor gets the write. B must copy the name to C.
// Count every outgoing packet, including the ones we drop.
struct Traffic {
  size_t packets = 0;
  size_t bytes = 0;

  std::string Send(Step step, Peer target) {
    std::string message;
    for (auto& packet : step.outgoing) {
      ++packets;
      bytes += packet.bytes.size();
      if (packet.to == target) {
        message = std::move(packet.bytes);
      }
    }

    if (message.empty()) {
      throw std::logic_error("Missing register packet");
    }
    return message;
  }
};

void CheckRead(const Step& step, uint64_t sequence, const std::string& value) {
  const auto& read = std::get<ReadResult>(step.completed.value());
  if (read.request != Request{1, sequence} || read.tag != Tag{1, 0} || read.value != value || !step.outgoing.empty()) {
    throw std::logic_error("Wrong value after write-back");
  }
}

void AbdRecover(benchmark::State& state) {
  const Options a{"sign", 0, 3, 0, "Gale"};
  const Options b{"sign", 1, 3, 0, "Gale"};
  const Options c{"sign", 2, 3, 0, "Gale"};
  const std::string value(state.range(0), '\0');
  Traffic traffic;
  size_t saves = 0;
  size_t saved = 0;

  for (auto _ : state) {
    Disk first, second, third;
    traffic = {};
    auto carol = Register::Create(c, third);
    {
      auto bob = Register::Create(b, second);
      const auto query = traffic.Send(bob.BeginRead(), 0);
      std::string report;
      {
        auto alice = Register::Create(a, first);
        auto write = alice.BeginWrite(value);
        if (write.started != Request{0, 1} || write.completed) {
          throw std::logic_error("Write finished without a majority");
        }
        traffic.Send(std::move(write), 1);
        report = traffic.Send(alice.Receive(1, query), 1);
      }

      // C saves the copy and loses its acknowledgment. A retry must
      // use the same request number and leave C's generation alone.
      const auto copy = traffic.Send(bob.Receive(0, report), 2);
      traffic.Send(carol.Receive(1, copy), 1);
      const auto retry = traffic.Send(bob.Retry(), 2);
      if (retry != copy || third.saves != 2) {
        throw std::logic_error("Lost the first copy");
      }

      const auto ack = traffic.Send(carol.Receive(1, retry), 1);
      CheckRead(bob.Receive(2, ack), 1, value);
    }

    // B has to spend a new request number on the second read. C can
    // answer its query and acknowledge the write-back without a save.
    auto bob = Register::Reopen(b, second);
    const auto query = traffic.Send(bob.BeginRead(), 2);
    const auto report = traffic.Send(carol.Receive(1, query), 1);
    const auto copy = traffic.Send(bob.Receive(2, report), 2);
    const auto ack = traffic.Send(carol.Receive(1, copy), 1);
    CheckRead(bob.Receive(2, ack), 2, value);

    saves = first.saves + second.saves + third.saves;
    saved = first.bytes + second.bytes + third.bytes;

    // Ten packets and four images carry the new name. The remaining
    // bytes include all three initial images and the first read's save.
    if (first.saves != 2 || second.saves != 4 || third.saves != 2 || traffic.packets != 17 ||
        traffic.bytes != 1554 + 10 * value.size() || saved != 920 + 4 * value.size()) {
      throw std::logic_error("Unexpected work during register recovery");
    }
  }

  state.counters["packets"] = traffic.packets;
  state.counters["wire_bytes"] = traffic.bytes;
  state.counters["saves"] = saves;
  state.counters["disk_bytes"] = saved;
}

void AbdRead(benchmark::State& state) { Measure(state, Call::kRead); }
void AbdSingleWrite(benchmark::State& state) { Measure(state, Call::kSingleWrite); }
void AbdWrite(benchmark::State& state) { Measure(state, Call::kMultiWrite); }
void AbdTimeout(benchmark::State& state) { Measure(state, Call::kIsolated); }

BENCHMARK(AbdRead)->Arg(1)->Arg(5)->UseManualTime();
BENCHMARK(AbdSingleWrite)->Arg(1)->UseManualTime();
BENCHMARK(AbdWrite)->Arg(1)->Arg(5)->UseManualTime();
BENCHMARK(AbdTimeout)->Arg(1)->UseManualTime();
BENCHMARK(AbdRecover)->Arg(64)->Arg(4096)->Arg(kMaxValue);

}  // namespace
}  // namespace quorumkit::abd
