// Can one pause at the front desk convince all three neighbors it died?
// Try every initial sample. Run the same clock with each detector policy.
#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include "desk.hpp"

namespace {

using Node = uint64_t;
using Offsets = std::array<uint64_t, 4>;
constexpr Node kPrinter = 2;
constexpr Node kNone = 4;
constexpr uint64_t kPeriod = 10;
constexpr uint64_t kEnd = 120;

// The order also pairs each Lifeguard run with its basic SWIM run in
// saved swim2 recordings. The last pair shares one crowded gossip slot.
constexpr std::string_view kTrials[] = {
    "crash",         "quiet",        "relay",       "silent",        "well",        "cut",
    "pause",         "crash+pace",   "well+pace",   "cut+pace",      "pause+pace",  "crash+confirm",
    "relay+confirm", "well+confirm", "cut+confirm", "pause+confirm", "crash+buddy", "well+buddy",
    "cut+buddy",     "pause+buddy",  "crowded",     "crowded+buddy"};

struct Trial {
  std::string_view name;
  std::string_view fault;
  uint64_t policy;

  explicit Trial(std::string_view trial) : name(trial), fault(trial.substr(0, trial.find('+'))) {
    if (std::ranges::find(kTrials, trial) == std::end(kTrials)) {
      throw std::invalid_argument("Unknown SWIM trial");
    }

    // Match the four entries in SwimDesk.Native.create.
    policy = 0;
    if (trial.ends_with("+pace")) policy = 1;
    if (trial.ends_with("+confirm")) policy = 2;
    if (trial.ends_with("+buddy")) policy = 3;
  }

  bool Relay() const { return fault == "relay" || fault == "silent"; }

  bool Stopped(Node node) const { return node == kPrinter && (Relay() || fault == "crash" || fault == "quiet"); }

  // A stopped desk has no starting sample. Count that run once.
  size_t Samples(Node node) const { return Stopped(node) ? 1 : Roster(node).size(); }

  bool Drop(Node from, Node to) const { return Stopped(to) || (fault == "cut" && from == kPrinter && to == 0); }

  uint64_t Room() const {
    if (fault == "quiet" || fault == "silent") return 0;
    return fault == "crowded" ? 1 : 2;
  }

  uint64_t Ready(Node node, uint64_t due) const {
    const bool paused = fault == "pause" || fault == "crowded";
    return paused && node == 0 && due >= 1 && due < 36 ? 36 : due;
  }

  // In a relay trial only A samples the printer. If B or D hears of
  // its death, a gossip packet must have carried the report there.
  std::vector<Node> Roster(Node node) const {
    std::vector<Node> peers;
    for (Node other = 0; other < 4; ++other) {
      if (node != other && !(Relay() && node != 0 && other == kPrinter)) {
        peers.push_back(other);
      }
    }
    return peers;
  }
};

struct Flight {
  uint64_t number;
  Node sender;
  Node to;
  trial::Object payload;
};

class Network {
 public:
  Network(Trial trial, const Offsets& offsets) : trial_(trial) {
    for (Node node = 0; node < 4; ++node) {
      desks_.emplace_back(node, trial.Room(), trial.policy);
      auto& peers = peers_[node];
      peers = trial.Roster(node);
      std::rotate(peers.begin(), peers.begin() + offsets[node], peers.end());
    }
  }

  void Run() {
    for (;;) {
      // An ACK queued during the pause cannot cancel a deadline that
      // the desk already missed. Run each desk's due timers first.
      for (Node node = 0; node < 4; ++node) {
        if (!Awake(node)) continue;

        auto& desk = desks_[node];
        while (desk.Due() <= now_) {
          Publish(node, desk.Timeout(now_));
        }
      }

      Deliver();
      if (now_ == kEnd) break;

      if (now_ % kPeriod == 0) {
        for (Node node = 0; node < 4; ++node) {
          if (Awake(node)) Probe(node);
        }
      }
      Advance();
    }

    if (!packets_.empty() || !std::ranges::all_of(desks_, &trial::Desk::Idle)) {
      throw std::runtime_error("Packets or timers left at 120 ms");
    }
  }

 private:
  bool Awake(Node node) const { return !trial_.Stopped(node) && trial_.Ready(node, now_) == now_; }

  void Publish(Node node, trial::Effects out) {
    for (const auto& line : out.lines) std::cout << line << '\n';

    for (auto& packet : out.outgoing) {
      const auto number = sent_++;
      const bool drop = trial_.Drop(node, packet.to);
      std::cout << now_ << ' ' << node << (drop ? " drop " : " send ") << number << ' ' << packet.to << ' '
                << packet.label << '\n';
      if (drop) continue;

      // Every hop takes 1 ms. A paused receiver reads all the waiting
      // packets in send order, including the helpers' NACKs.
      const auto due = trial_.Ready(packet.to, now_ + 1);
      packets_.emplace(due, Flight{number, node, packet.to, std::move(packet.payload)});
    }
  }

  void Deliver() {
    while (!packets_.empty() && packets_.begin()->first == now_) {
      auto first = packets_.extract(packets_.begin());
      auto& p = first.mapped();
      Publish(p.to, desks_.at(p.to).Receive(now_, p.number, p.sender, std::move(p.payload)));
    }
  }

  void Probe(Node node) {
    auto& desk = desks_[node];
    const auto& peers = peers_[node];
    Node subject = kNone;
    Node helper = kNone;

    // Time advances the sample even when the desk sleeps through a
    // period. Skip missed starts. A dead peer cannot help with a probe.
    for (size_t i = 0; i < peers.size(); ++i) {
      const auto peer = peers[(now_ / kPeriod + i) % peers.size()];
      if (!desk.Eligible(now_, peer)) continue;

      if (subject != kNone) {
        helper = peer;
        break;
      }

      subject = peer;
    }

    if (subject != kNone) Publish(node, desk.Probe(now_, subject, helper));
  }

  void Advance() {
    uint64_t next = (now_ / kPeriod + 1) * kPeriod;
    if (!packets_.empty()) next = std::min(next, packets_.begin()->first);

    for (Node node = 0; node < 4; ++node) {
      if (!trial_.Stopped(node)) next = std::min(next, trial_.Ready(node, desks_[node].Due()));
    }

    if (next <= now_) throw std::logic_error("Missed a SWIM event");
    now_ = next;
  }

  Trial trial_;
  std::array<std::vector<Node>, 4> peers_;
  std::vector<trial::Desk> desks_;
  std::multimap<uint64_t, Flight> packets_;
  uint64_t now_ = 0;
  uint64_t sent_ = 0;
};

void Run(Trial trial, Offsets offsets) {
  std::cout << "swim2 " << trial.name;
  for (auto offset : offsets) std::cout << ' ' << offset;
  std::cout << '\n';

  Network(trial, offsets).Run();
}

void Enumerate(Trial trial, Offsets offsets = {}, Node node = 0) {
  if (node == offsets.size()) return Run(trial, offsets);

  const auto count = trial.Samples(node);
  for (uint64_t offset = 0; offset < count; ++offset) {
    offsets[node] = offset;
    Enumerate(trial, offsets, node + 1);
  }
}

}  // namespace

int main(int argc, char** argv) try {
  if (argc == 1) {
    trial::Initialize();
    for (auto name : kTrials) Enumerate(Trial(name));
  } else if (argc == 6) {
    const Trial trial(argv[1]);
    Offsets offsets{};
    for (Node node = 0; node < offsets.size(); ++node) {
      const std::string_view value(argv[node + 2]);
      if (value.size() != 1 || value[0] < '0' || value[0] >= '0' + static_cast<int>(trial.Samples(node))) {
        throw std::invalid_argument("Offset outside the desk's sample");
      }
      offsets[node] = value[0] - '0';
    }

    // Bad arguments need no detectors. Finish validation before Lean
    // allocates the process-wide tables for the experiment.
    trial::Initialize();
    Run(trial, offsets);
  } else {
    throw std::invalid_argument("Usage: swim_schedule [trial A B C D]");
  }

  return std::cout.flush() ? 0 : 1;
} catch (const std::invalid_argument& error) {
  std::cerr << error.what() << '\n';
  return 2;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
