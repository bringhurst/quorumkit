// Can the south office acknowledge a disk job while it is still in the queue?
#include <algorithm>
#include <deque>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "quorumkit/raft/driver.hpp"
#include "quorumkit/raft/volatile_storage.hpp"
#include "record.hpp"

namespace {
namespace raft = quorumkit::raft;
namespace wire = raft::protocol;
using Log = std::vector<std::string>;

void Check(std::error_code error) {
  if (error) {
    throw std::system_error(error);
  }
}

void Require(bool ok, const char* message) {
  if (!ok) {
    throw std::runtime_error(message);
  }
}

struct Voter {
  raft::MemoryDisk disk;
  Log names;
  std::unique_ptr<raft::Driver> driver;

  raft::ReplicaView View() const {
    raft::ReplicaView view;
    Check(driver->GetView(view));
    return view;
  }
};

struct Packet {
  std::string from;
  raft::OutboundRequest message;
};

class Registry {
 public:
  void Run(bool early) {
    for (const auto& peer : voters_.peers) {
      Open(peer);
    }

    // The first timer elects the north office. Commit the original name
    // everywhere before choosing which disk will lose the correction.
    auto& north = nodes_.at("a");
    auto& archive = nodes_.at("c");
    Until([&] { return north.View().leader_ready; });
    Submit("a", "Dave");
    Until(
        [&] { return std::ranges::all_of(nodes_, [](const auto& pair) { return pair.second.names == Log{"Dave"}; }); });

    auto delayed = PowerCut(early);
    const Log before = north.names;
    Until([&] { return archive.View().leader_ready; });
    const auto replacement = Submit("c", "Shirley");
    Until([&] { return archive.driver->AppliedIndex() >= replacement.index; });
    Require(archive.names == Log{"Dave", "Shirley"}, "the archive applied the wrong prefix");
    Trace("archive replied Shirley");

    // Heal the link and reopen A on its disk. The delayed append from A
    // must fail at C. Its reply belongs to A's previous driver instance.
    isolated_ = false;
    Open("a");
    const auto reply = Deliver(delayed);
    Require(!std::get<wire::AppendResponse>(reply).success, "archive accepted an old leader");
    Check(north.driver->Complete(now_, delayed.message.token, &reply));
    Until([&] { return north.names == archive.names && nodes_.at("b").names == archive.names; });
    Trace("north reopened with Shirley");

    registry::Record({7, 10, before});
    registry::Record({7, 20, archive.names});
  }

 private:
  void Trace(std::string_view event) const { std::cerr << now_ << " ms: " << event << '\n'; }

  void Open(const std::string& peer) {
    auto& node = nodes_[peer];
    node.driver.reset();
    node.names.clear();

    // Only application entries count as names. Raft's opening barrier
    // has a log index of its own, so record offsets start separately at 0.
    const auto apply = [&node](uint64_t, raft::LogEntry entry) {
      if (entry.kind == raft::EntryKind::kData) {
        node.names.push_back(std::move(entry.data));
      }

      return std::error_code{};
    };

    const raft::DriverOptions options{
        .election_timeout_ms = timeouts_.at(peer), .election_jitter_ms = 0, .heartbeat_ms = 10};
    std::error_code error;
    node.driver = raft::Driver::Open({"registry", peer, voters_}, options,
                                     std::make_unique<raft::VolatileStorage>(node.disk), {}, now_, apply, error);
    Check(error);
  }

  raft::LogPosition Submit(const std::string& peer, std::string_view name) {
    auto& node = nodes_.at(peer);
    raft::LogPosition position;
    Check(node.driver->Submit(now_, node.View().term, name, position));
    Collect(peer);
    return position;
  }

  void Collect(const std::string& peer) {
    for (auto& request : nodes_.at(peer).driver->TakeRequests()) {
      network_.push_back({peer, std::move(request)});
    }
  }

  raft::Reply Deliver(Packet& packet) {
    auto& [token, request] = packet.message;
    auto& target = *nodes_.at(token.peer).driver;
    if (const auto* vote = std::get_if<wire::VoteRequest>(&request)) {
      wire::VoteResponse reply;
      Check(target.ReceiveVote(now_, *vote, token.kind == raft::RequestKind::kPreVote, reply));
      return reply;
    }

    // The normal path runs the disk job and hands the completion back
    // to the driver before giving the leader an acknowledgment.
    raft::AppendWrite write;
    Check(target.PrepareAppend(now_, std::get<wire::AppendRequest>(std::move(request)), write));
    wire::AppendResponse reply;
    Check(target.CompleteAppend(now_, std::move(write).Run(), reply));
    return reply;
  }

  void Drain() {
    while (!network_.empty()) {
      auto packet = std::move(network_.front());
      network_.pop_front();
      const auto& token = packet.message.token;
      auto& sender = *nodes_.at(packet.from).driver;

      if (isolated_ && (packet.from == "a" || token.peer == "a")) {
        Check(sender.Complete(now_, token, nullptr));
      } else {
        const auto reply = Deliver(packet);
        Collect(token.peer);
        Check(sender.Complete(now_, token, &reply));
      }

      Collect(packet.from);
    }
  }

  // Packets take zero virtual time unless the scenario sets one aside.
  // With an empty queue, jump to the next driver deadline in milliseconds.
  template <class Ready>
  void Until(Ready ready) {
    Drain();
    const auto end = now_ + 1000;
    while (!ready()) {
      auto next = end;
      for (const auto& [peer, node] : nodes_) {
        next = std::min(next, node.driver->NextDeadline().value());
      }

      Require(now_ < next && next < end, "no progress before the virtual deadline");
      now_ = next;
      for (auto& [peer, node] : nodes_) {
        Check(node.driver->Tick(now_));
        Collect(peer);
      }
      Drain();
    }
  }

  Packet PowerCut(bool early) {
    auto& north = nodes_.at("a");
    auto& south = nodes_.at("b");
    const auto position = Submit("a", "Steve");
    Require(north.disk.log.back().data == "Steve", "north did not save Steve");
    Require(network_.size() == 2, "expected one append per follower");
    if (network_.front().message.token.peer != "b") {
      std::swap(network_.front(), network_.back());
    }

    auto packet = std::move(network_.front());
    network_.pop_front();
    auto delayed = std::move(network_.front());
    network_.pop_front();
    Require(packet.message.token.peer == "b" && delayed.message.token.peer == "c", "wrong destinations");

    raft::AppendWrite write;
    auto& append = std::get<wire::AppendRequest>(packet.message.request);
    Require(append.entries.size() == 1 && append.entries.front().data == "Steve", "wrong disk job");
    Check(south.driver->PrepareAppend(now_, std::move(append), write));
    Trace("north saved Steve, south queued Steve, archive packet delayed");

    if (early) {
      // Fault injection: pretend the job finished. The driver has issued
      // no such reply. Never use this rule in a transport adapter.
      const raft::Reply lie = wire::AppendResponse{position.term, true, position.index};
      Check(north.driver->Complete(now_, packet.message.token, &lie));
    }

    const bool applied = north.driver->AppliedIndex() >= position.index;
    Require(applied == early, "unexpected application before the power cut");
    Trace(applied ? "north replied Steve" : "Alice has no reply");
    isolated_ = true;

    // Drop the unstarted job before reopening its disk. The old leader
    // can no longer reach a majority. B and C have only the first name.
    (void)std::move(write).Cancel();
    Open("b");
    Require(south.disk.log.back().data == "Dave", "unflushed bytes survived");
    Trace("south restarted without Steve");
    return delayed;
  }

  const raft::VoterConfiguration voters_{{"a", "b", "c"}, {}};
  // Stagger the election timers so A leads first and C can succeed it.
  const std::map<std::string, uint32_t> timeouts_{{"a", 40}, {"b", 90}, {"c", 65}};
  std::map<std::string, Voter> nodes_;
  std::deque<Packet> network_;
  raft::TimeMs now_ = 0;
  bool isolated_ = false;
};
}  // namespace

int main(int argc, char** argv) {
  const std::string_view rule = argc == 2 ? argv[1] : "";
  if (rule != "flush" && rule != "queue") {
    std::cerr << "Usage: acknowledge flush|queue\n";
    return 1;
  }

  try {
    Registry().Run(rule == "queue");
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
