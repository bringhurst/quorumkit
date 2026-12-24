#include <algorithm>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "oracle.hpp"

namespace quorumkit::paxos::test {

// Can A's old accept arrive in the middle of B's takeover? Give every
// packet a virtual delivery time and break ties by send order. A crash
// leaves packets in flight. One seed replays the workload and the network.
class Simulation {
 public:
  Simulation(uint64_t seed, quorumkit_paxos_configuration quorum)
      : random_(seed), quorum_(quorum), peers_(quorum.size) {
    trace_ << "seed=" << seed << " disks=empty peers=" << quorum.size << " prepare=" << quorum.prepare_count
           << " accept=" << quorum.accept_count << '\n';
    for (Peer peer = 0; peer < peers_.size(); ++peer) {
      Restart(peer);
    }
  }

  std::string Run() {
    Start(0);
    Drain();
    Check(Leader(0), "Failed to prepare on a healthy network");

    // Put several slots in flight before cutting the first link.
    for (int i = 0; i < 4; ++i) {
      Submit(0);
    }

    faults_ = true;
    for (int event = 0; event < 350; ++event) {
      ++now_;
      const Peer peer = Pick(peers_.size());
      switch (Pick(16)) {
        case 0:
          if (peers_[peer].driver) {
            trace_ << now_ << " crash " << peer << '\n';
            peers_[peer].driver.reset();
          } else {
            Restart(peer);
          }
          break;
        case 1:
          peers_[peer].side = !peers_[peer].side;
          trace_ << now_ << " partition " << peer << ' ' << peers_[peer].side << '\n';
          break;
        case 2:
          Start(peer);
          break;
        case 3:
          trace_ << now_ << " retry " << peer << '\n';
          Act(peer, [](Driver& driver) { return driver.Retry(); });
          break;
        case 4:
        case 5:
          if (Leader(peer)) {
            Submit(peer);
          }
          break;
        default:
          if (!queue_.empty()) {
            Deliver();
          }
      }
    }
    RecoverGroup();
    return trace_.str();
  }

  std::string Trace() const { return trace_.str(); }

  // Two packets can have the same length and delivery time yet carry
  // different orders. Compare every byte of the replay too.
  bool SameBytes(const Simulation& other) const { return records_ == other.records_; }

 private:
  struct PeerState {
    std::unique_ptr<Driver> driver;
    std::optional<std::string> disk;
    Slot applied = 0;
    bool side = false;
  };

  struct Envelope {
    Peer from;
    Packet packet;
  };

  struct PowerCut {};

  uint64_t Pick(uint64_t choices) { return random_() % choices; }

  void Save(const Options& options, std::string image) {
    const auto cut = faults_ ? Pick(16) : 2;
    trace_ << now_ << " save " << options.peer << ' ' << image.size() << '\n';
    if (cut == 0) {
      trace_ << "cut before write\n";
      throw PowerCut{};
    }

    records_.push_back(image);
    oracle_.Saved(options, image);
    peers_[options.peer].disk = std::move(image);
    if (cut == 1) {
      trace_ << "cut after write\n";
      throw PowerCut{};
    }
  }

  void Restart(Peer id) {
    auto& peer = peers_[id];
    peer.driver.reset();
    peer.applied = 0;
    const Options options{"drawing", id, quorum_};
    peer.driver = std::make_unique<Driver>(
        options, [this, options](std::string image) { Save(options, std::move(image)); }, peer.disk);
    trace_ << now_ << " restart " << id << ' ' << peer.driver->GetStatus().promised << '\n';
  }

  void Schedule(Peer from, const Packet& packet) {
    const auto at = now_ + 1 + Pick(12);
    trace_ << now_ << " send " << sequence_ << ' ' << from << " -> " << packet.to << " at " << at << '\n';
    records_.push_back(packet.bytes);
    queue_.emplace(std::pair{at, sequence_++}, Envelope{from, packet});
  }

  template <class Action>
  void Act(Peer id, Action action) {
    auto& peer = peers_[id];
    if (!peer.driver) {
      trace_ << now_ << " offline " << id << '\n';
      return;
    }

    Step step;
    try {
      step = action(*peer.driver);
    } catch (const PowerCut&) {
      Restart(id);
      return;
    }

    for (const auto& decision : step.ready) {
      trace_ << now_ << " apply " << id << ' ' << decision.slot << ' ' << decision.command.value_or("skip") << '\n';
      oracle_.Delivered(decision, peer.applied);
      ++peer.applied;
    }
    Check(peer.driver->GetStatus().delivered == peer.applied, "Mismatched delivery cursor");

    for (const auto& packet : step.outgoing) {
      Schedule(id, packet);
      if (faults_ && Pick(5) == 0) {
        Schedule(id, packet);
      }
    }
  }

  void Deliver() {
    auto event = queue_.extract(queue_.begin());
    const auto [time, sequence] = event.key();
    now_ = std::max(now_, time);
    const auto& [from, packet] = event.mapped();
    const auto to = packet.to;
    if (peers_[from].side != peers_[to].side || (faults_ && Pick(6) == 0)) {
      trace_ << now_ << " drop " << sequence << '\n';
      return;
    }

    trace_ << now_ << " deliver " << sequence << '\n';
    Act(to, [&](Driver& driver) { return driver.Receive(from, packet.bytes); });
  }

  void Drain() {
    while (!queue_.empty()) {
      Deliver();
    }
  }

  bool Leader(Peer peer) const {
    return peers_[peer].driver && peers_[peer].driver->GetStatus().phase == Phase::kLeader;
  }

  void Start(Peer peer) {
    trace_ << now_ << " prepare " << peer << '\n';
    Act(peer, [](Driver& driver) { return driver.Prepare(); });
  }

  void Submit(Peer peer) {
    const auto order = "order" + std::to_string(++orders_);
    oracle_.Offered(order);
    trace_ << now_ << " submit " << peer << ' ' << order << '\n';
    Act(peer, [&](Driver& driver) { return driver.Submit(order); });
  }

  void RecoverGroup() {
    // Safety holds throughout the partition. For progress, reconnect
    // everyone, deliver old messages and give one proposer a clear run.
    trace_ << now_ << " heal\n";
    faults_ = false;
    for (auto& peer : peers_) {
      peer.side = false;
    }
    Drain();

    Peer candidate = 0;
    for (Peer id = 0; id < peers_.size(); ++id) {
      Restart(id);
      if (peers_[id].driver->GetStatus().promised > peers_[candidate].driver->GetStatus().promised) {
        candidate = id;
      }
    }
    const auto last = oracle_.LastChoice();
    Start(candidate);
    Drain();
    Check(Leader(candidate), "Takeover stalled after healing");
    Check(peers_[candidate].applied >= last, "Missing a choice after takeover");
    const auto recovered = oracle_.LastChoice();
    Submit(candidate);
    Drain();
    Check(oracle_.LastChoice() == recovered + 1, "No new command after recovery");
    for (const auto& peer : peers_) {
      Check(peer.applied == oracle_.LastChoice(), "A learner still has a hole");
    }
  }

  std::mt19937_64 random_;
  quorumkit_paxos_configuration quorum_;
  std::vector<PeerState> peers_;
  Oracle oracle_;
  std::map<std::pair<uint64_t, uint64_t>, Envelope> queue_;
  uint64_t now_ = 0;
  uint64_t sequence_ = 0;
  uint64_t orders_ = 0;
  bool faults_ = false;
  std::ostringstream trace_;
  std::vector<std::string> records_;
};

}  // namespace quorumkit::paxos::test

int main(int argc, char** argv) {
  using quorumkit::paxos::test::Check;
  using quorumkit::paxos::test::Simulation;

  const uint64_t seed = argc > 1 ? std::stoull(argv[1]) : 42;
  for (const auto group : {quorumkit_paxos_configuration{1, 1, 1}, {3, 2, 2}, {5, 3, 3}, {5, 4, 2}, {5, 5, 1}}) {
    Simulation run(seed, group);
    Simulation replay(seed, group);
    try {
      const auto trace = run.Run();
      Check(trace == replay.Run() && run.SameBytes(replay), "Replay diverged");
      if (argc > 2 && std::string_view(argv[2]) == "--trace") {
        std::cout << trace;
      }
    } catch (const std::exception& failure) {
      std::cerr << run.Trace() << "Replay:\n" << replay.Trace() << failure.what() << '\n';
      return 1;
    }
  }
}
