#include "simulation.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "../../cpp/paxos/notebook.hpp"
#include "oracle.hpp"
#include "workload.hpp"

namespace quorumkit::paxos::test {

// Can A's old accept arrive in the middle of B's takeover? Give every
// packet a virtual delivery time and break ties by send order. A crash
// leaves packets in flight. Replay checks every send before it enters
// the queue and every save before it can reach the oracle.
template <class Group>
class Simulation {
 public:
  Simulation(uint64_t seed, Group group, Journal& journal, std::ostream& trace)
      : journal_(journal), workload_(journal, seed), peers_(Size(group)), trace_(trace) {
    Log("seed=", seed, " disks=empty peers=", peers_.size(), " ", Policy(group));

    for (Peer peer = 0; peer < peers_.size(); ++peer) {
      journal_.Expect("host " + std::to_string(peer) + " peer " + std::to_string(peer) + " empty");
      auto& node = peers_[peer];
      node.options = group;
      node.options.peer = peer;
      node.disk.publish = [this, peer](paxos::Journal::Update update) { Save(peers_[peer], std::move(update)); };
      node.driver.emplace(Driver::Create(node.options, node.disk));
      Log(now_, " create ", peer);
    }
  }

  void Run() {
    Start(0);
    Drain();
    Check(Leader(0), "Failed to prepare on a healthy network");

    // Put several slots in flight before cutting the first link.
    for (int i = 0; i < 4; ++i) {
      Submit(0);
    }

    Read(0);
    faults_ = true;
    while (workload_.Tick()) {
      ++now_;
      const Peer peer = workload_.Target(peers_.size());
      switch (workload_.Action()) {
        case 0:
          if (peers_[peer].driver) {
            Log(now_, " crash ", peer);
            peers_[peer].driver.reset();
          } else {
            Restart(peer);
          }
          break;
        case 1:
          peers_[peer].side = !peers_[peer].side;
          Log(now_, " partition ", peer, ' ', peers_[peer].side);
          break;
        case 2:
          Start(peer);
          break;
        case 3:
          Log(now_, " retry ", peer, " timer=", ++timer_);
          Act(peer, [](Driver& driver) { return driver.Retry(); });
          break;
        case 4:
        case 5:
          if (Leader(peer)) {
            Submit(peer);
          }
          break;
        case 6:
          if (Leader(peer)) {
            Read(peer);
          }
          break;
        default:
          if (!queue_.empty()) {
            Deliver();
          }
      }
    }
    RecoverGroup();
  }

 private:
  static std::string Policy(const Options& group) {
    return "prepare=" + std::to_string(group.quorum.prepare_count) +
           " accept=" + std::to_string(group.quorum.accept_count);
  }

  static std::string Policy(const FamilyOptions& group) {
    std::ostringstream out;
    out << "prepare sets";
    for (auto row : group.prepares) {
      out << ' ' << row;
    }
    out << " accept sets";
    for (auto column : group.accepts) {
      out << ' ' << column;
    }
    return out.str();
  }

  struct PeerState {
    Group options;
    Notebook disk;
    std::optional<Driver> driver;
    Slot applied = 0;
    bool side = false;
  };

  struct Envelope {
    Peer from;
    Packet packet;
  };

  struct PowerCut {};

  template <class... Fields>
  void Log(const Fields&... fields) {
    std::ostringstream line;
    (line << ... << fields);
    trace_ << line.str() << '\n';
    journal_.Expect("event " + line.str());
  }

  void Save(PeerState& peer, paxos::Journal::Update update) {
    const auto& next = update.next;
    Log(now_, " save ", peer.options.peer, ' ', update.data.size(), " disk=", ++save_, " base=", next.base,
        " sequence=", next.sequence, " bytes=", next.bytes);
    journal_.Expect((update.StartsBase() ? "base " : "batch ") + Hex(update.data));

    const auto cut = faults_ ? workload_.Cut() : 2;
    if (cut == 0) {
      Log("cut before write");
      throw PowerCut{};
    }

    peer.disk.Commit(std::move(update));
    oracle_.Saved(peer.options, *peer.disk.image);
    if (cut == 1) {
      Log("cut after write");
      throw PowerCut{};
    }
  }

  void Restart(Peer id) {
    auto& peer = peers_[id];
    peer.driver.reset();
    peer.applied = 0;
    peer.driver.emplace(Driver::Reopen(peer.options, peer.disk));
    Log(now_, " restart ", id, ' ', peer.driver->GetStatus().promised);
  }

  void Schedule(Peer from, const Packet& packet) {
    const auto at = now_ + workload_.Delay();
    Log(now_, " send ", sequence_, ' ', from, " -> ", packet.to, " at ", at);
    journal_.Expect("packet " + Hex(packet.bytes));

    oracle_.Sent(peers_[from].options, packet);
    queue_.emplace(std::pair{at, sequence_++}, Envelope{from, packet});
  }

  template <class Action>
  void Act(Peer id, Action action) {
    auto& peer = peers_[id];
    if (!peer.driver) {
      Log(now_, " offline ", id);
      return;
    }

    Step step;
    try {
      step = action(*peer.driver);
    } catch (const PowerCut&) {
      Restart(id);
      return;
    }

    Publish(id, step);
    while (step.more) {
      Log(now_, " continue ", id);
      step = peer.driver->Retry();
      Publish(id, step);
    }
  }

  void Publish(Peer id, const Step& step) {
    auto& peer = peers_[id];
    journal_.Expect("slot " + std::to_string(step.submitted));
    for (const auto& decision : step.ready) {
      if (decision.barrier) {
        Log(now_, " marker ", id, ' ', decision.slot, " origin=", decision.barrier->ballot);
      } else {
        Log(now_, " apply ", id, ' ', decision.slot, ' ', decision.command ? Hex(*decision.command) : "skip");
      }
      oracle_.Delivered(peer.options.group, decision, peer.applied);
      ++peer.applied;
    }
    Check(peer.driver->GetStatus().delivered == peer.applied, "Mismatched delivery cursor");

    for (const auto& packet : step.outgoing) {
      Schedule(id, packet);
      if (faults_ && workload_.Duplicate()) {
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
    if (peers_[from].side != peers_[to].side || (faults_ && workload_.Lose())) {
      Log(now_, " drop ", sequence);
      return;
    }

    Log(now_, " deliver ", sequence);
    Act(to, [&](Driver& driver) {
      oracle_.Received(peers_[to].options, from, packet.bytes);
      return driver.Receive(from, packet.bytes);
    });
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
    Log(now_, " prepare ", peer);
    Act(peer, [](Driver& driver) { return driver.Prepare(); });
  }

  void Submit(Peer peer) {
    const auto command = workload_.Command();
    oracle_.Offered(command);
    Log(now_, " submit ", peer, " call=", ++calls_);
    Act(peer, [&](Driver& driver) { return driver.Submit(command); });
  }

  ReadBarrier Read(Peer peer) {
    const auto expected = oracle_.Read(peers_[peer].options);
    Log(now_, " read ", peer, " call=", ++calls_, " slot=", expected.slot, " ballot=", expected.ballot);
    Act(peer, [&](Driver& driver) {
      auto step = driver.BeginReadBarrier();
      Check(step.started_read == expected && step.submitted == 0, "Wrong ticket at read admission");
      return step;
    });
    return expected;
  }

  void RecoverGroup() {
    // Safety holds throughout the partition. For progress, reconnect
    // everyone, deliver old messages and give one proposer a clear run.
    Log(now_, " heal");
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
    const auto read = Read(candidate);
    Drain();
    Check(oracle_.Chosen(read) && read.slot == recovered + 2, "No fresh read after recovery");
    for (const auto& peer : peers_) {
      Check(peer.applied == oracle_.LastChoice(), "A learner still has a hole");
    }
  }

  Journal& journal_;
  Workload workload_;
  std::vector<PeerState> peers_;
  Oracle oracle_;
  std::map<std::pair<uint64_t, uint64_t>, Envelope> queue_;
  uint64_t now_ = 0;
  uint64_t sequence_ = 0;
  uint64_t calls_ = 0;
  uint64_t timer_ = 0;
  uint64_t save_ = 0;
  bool faults_ = false;
  std::ostream& trace_;
};

void Run(Journal& journal, uint64_t seed, std::ostream& trace) {
  journal.Expect(
      "workload drawing/6 "
      "features=create,delay,loss,duplicate,partition,crash,retry,power-cut,read,saved-vote,received,grid");
  for (const auto group : {quorumkit_paxos_configuration{1, 1, 1}, {3, 2, 2}, {5, 3, 3}, {5, 4, 2}, {5, 5, 1}}) {
    Simulation(seed, Options{"drawing", 0, group}, journal, trace).Run();
  }

  const FamilyOptions grid{"drawing", 0, 6, {7, 56}, {9, 18, 36}};
  Simulation(seed, grid, journal, trace).Run();
  journal.Finish();
}

}  // namespace quorumkit::paxos::test
