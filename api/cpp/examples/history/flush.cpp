// Can the south office acknowledge a disk job while it is still in the queue?
#include <algorithm>
#include <deque>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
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

// A published image survives driver restart with the simulated disk.
// Capture the name history and its Raft boundary in the same save.
struct Image {
  raft::SnapshotMetadata metadata;
  Log names;

  std::error_code Verify(const raft::SnapshotMetadata& expected) const {
    if (metadata.position.index != expected.position.index || metadata.position.term != expected.position.term ||
        metadata.voters.peers != expected.voters.peers || metadata.voters.old_peers != expected.voters.old_peers) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    return {};
  }
};

struct Voter {
  raft::MemoryDisk disk;
  std::optional<Image> saved;
  Log names;
  std::unique_ptr<raft::Driver> driver;

  raft::Startup Startup() {
    raft::Startup startup;
    startup.find_snapshot = [this](std::optional<raft::SnapshotMetadata>& result) {
      if (saved) {
        result = saved->metadata;
      }
      return std::error_code{};
    };
    startup.load_snapshot = [this](const raft::SnapshotMetadata& expected) {
      if (auto error = saved->Verify(expected)) {
        return error;
      }
      names = saved->names;
      return std::error_code{};
    };
    return startup;
  }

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
  void Run(std::string_view mode) {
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

    auto delayed = PowerCut(mode == "queue");
    const Log before = north.names;
    Until([&] { return archive.View().leader_ready; });

    // The old leader stays isolated while the new one changes the group.
    // Each variant still has to commit the replacement before replying.
    if (mode == "membership") {
      AddVoter();
    } else if (mode == "transfer") {
      Transfer();
    } else if (mode == "snapshot") {
      // The archive saves Dave and the opening barrier in its term. A
      // still has Steve at that same Raft index in the previous term.
      Check(archive.driver->SaveSnapshot(now_, [&](const raft::SnapshotMetadata& metadata) {
        archive.saved = Image{metadata, archive.names};
        return raft::SnapshotPublication{{}, true};
      }));
      const auto old = north.View().last_log;
      const auto saved = archive.saved->metadata.position;
      Require(old.index == saved.index && old.term < saved.term, "expected a divergent snapshot boundary");
      interrupt_ = true;
    }

    const std::string leader = mode == "transfer" ? "b" : "c";
    const auto& writer = nodes_.at(leader);
    const auto replacement = Submit(leader, "Shirley");
    Until([&] { return writer.driver->AppliedIndex() >= replacement.index; });
    Require(writer.names == Log{"Dave", "Shirley"}, "the new leader applied the wrong prefix");
    Trace(leader == "b" ? "south replied Shirley" : "archive replied Shirley");

    // Heal the link and reopen A on its disk. The delayed append from A
    // must fail at C. Its reply belongs to A's previous driver instance.
    isolated_ = false;
    Open("a");
    const auto reply = Deliver(delayed);
    Require(!std::get<wire::AppendResponse>(reply).success, "archive accepted an old leader");
    Check(north.driver->Complete(now_, delayed.message.token, &reply));
    Until([&] {
      return std::ranges::all_of(nodes_, [&](const auto& pair) { return pair.second.names == writer.names; });
    });
    if (mode == "snapshot") {
      Require(!interrupt_ && north.saved.has_value(), "the archive never installed its snapshot");
      Open("a");
      Require(north.names == Log{"Dave"} && north.disk.first == north.driver->AppliedIndex() + 1,
              "north failed to restore the published boundary");
      Until([&] { return north.names == writer.names; });
    }
    Trace("north reopened with Shirley");

    registry::Record({7, 10, before});
    registry::Record({7, 20, writer.names});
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
    node.driver =
        raft::Driver::Open({"registry", peer, voters_}, options, std::make_unique<raft::VolatileStorage>(node.disk),
                           node.Startup(), now_, apply, error);
    Check(error);
  }

  raft::LogPosition Submit(const std::string& peer, std::string_view name) {
    auto& node = nodes_.at(peer);
    raft::LogPosition position;
    Check(node.driver->Submit(now_, node.View().term, name, position));
    Collect(peer);
    return position;
  }

  raft::MembershipView ReadVoters() {
    auto& archive = nodes_.at("c");
    raft::MembershipRead read;
    Check(archive.driver->BeginMembershipRead(now_, archive.View().term, read));
    Collect("c");

    raft::MembershipView view;
    Until([&] {
      const auto error = archive.driver->CheckMembershipRead(read, view);
      if (error == std::errc::resource_unavailable_try_again) {
        return false;
      }

      Check(error);
      return true;
    });
    return view;
  }

  void AddVoter() {
    // The ferry computer starts outside the voter list. It must catch up
    // before B, C and D can form the new majority without A.
    Open("d");
    auto& archive = nodes_.at("c");
    const auto approval = ReadVoters();
    const std::vector<std::string> with_ferry{"a", "b", "c", "d"};
    Check(archive.driver->ChangeVoters(now_, approval, with_ferry));
    Collect("c");
    Until([&] { return !archive.View().changing_voters; });

    const auto final = ReadVoters();
    Require(final.voters.peers == with_ferry && final.voters.old_peers.empty() &&
                final.configuration_index > approval.configuration_index && final.applied >= final.configuration_index,
            "fourth voter missing from applied membership");
    const auto last = archive.View().last_log.index;
    const auto stale = archive.driver->ChangeVoters(now_, approval, {"b", "c", "d"});
    Require(stale == std::errc::operation_not_permitted && archive.View().last_log.index == last,
            "old approval changed the log");
    Trace("ferry joined, archive rejected the old approval");
  }

  void Transfer() {
    auto& archive = nodes_.at("c");
    const auto term = archive.View().term;
    Check(archive.driver->TransferLeadership(now_, term, "b"));
    Collect("c");
    Until([&] { return nodes_.at("b").View().leader_ready; });

    // A caller still holding C's old term must go through the new leader.
    raft::LogPosition position;
    Require(archive.driver->Submit(now_, term, "Steve", position) == std::errc::operation_not_permitted,
            "old leader accepted a late request");
    Trace("archive transferred leadership to south");
  }

  void Collect(const std::string& peer) {
    for (auto& request : nodes_.at(peer).driver->TakeRequests()) {
      network_.push_back({peer, std::move(request)});
    }
  }

  wire::SnapshotResponse Install(const wire::SnapshotRequest& offer) {
    auto& node = nodes_.at(offer.route.to);
    raft::SnapshotAdmission admission;
    Check(node.driver->BeginSnapshotInstall(now_, offer, [] { return std::error_code{}; }, admission));
    if (const auto* immediate = std::get_if<wire::SnapshotResponse>(&admission)) {
      return *immediate;
    }

    // Stage a copy off the live disk. A retry gets its own download ID.
    const auto image = nodes_.at(offer.route.from).saved.value();
    raft::StagedInstall stage;
    stage.verify = [&](const auto& expected) { return image.Verify(expected); };
    stage.actions.publish = [&] {
      node.saved = image;
      return std::error_code{};
    };
    stage.actions.load = [&] {
      node.names = node.saved->names;
      return std::error_code{};
    };

    const bool crash = std::exchange(interrupt_, false);
    if (crash) {
      Open(offer.route.to);
    }

    wire::SnapshotResponse reply;
    Check(node.driver->CompleteSnapshotInstall(now_, std::get<uint64_t>(admission), &stage, reply));
    if (crash) {
      Require(!reply.success && !node.saved, "late download published after restart");
      Trace("north rejected the interrupted download");
    } else {
      Require(reply.success && node.names == Log{"Dave"}, "snapshot included the next command");
      Trace("north installed Dave from the archive");
    }
    return reply;
  }

  raft::Reply Deliver(Packet& packet) {
    auto& [token, request] = packet.message;
    if (const auto* snapshot = std::get_if<wire::SnapshotRequest>(&request)) {
      return Install(*snapshot);
    }

    auto& target = *nodes_.at(token.peer).driver;
    if (const auto* vote = std::get_if<wire::VoteRequest>(&request)) {
      wire::VoteResponse reply;
      Check(target.ReceiveVote(now_, *vote, token.kind == raft::RequestKind::kPreVote, reply));
      return reply;
    }

    if (const auto* transfer = std::get_if<wire::TransferRequest>(&request)) {
      wire::TransferResponse reply;
      Check(target.ReceiveTransfer(now_, *transfer, reply));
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
    for (size_t round = 0; !ready(); ++round) {
      auto next = end;
      for (const auto& [peer, node] : nodes_) {
        next = std::min(next, node.driver->NextDeadline().value());
      }

      // A joint configuration asks for an immediate tick to start its
      // quorum timer. Limit rounds too, in case the clock never advances.
      Require(now_ <= next && next < end && round < 512, "no progress before the virtual deadline");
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
    Require(!north.disk.log.empty() && north.disk.log.back().data == "Steve", "north did not save Steve");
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
    Require(!south.disk.log.empty() && south.disk.log.back().data == "Dave", "unflushed bytes survived");
    Trace("south restarted without Steve");
    return delayed;
  }

  const raft::VoterConfiguration voters_{{"a", "b", "c"}, {}};
  // Stagger the election timers so A leads first and C can succeed it.
  const std::map<std::string, uint32_t> timeouts_{{"a", 40}, {"b", 90}, {"c", 65}, {"d", 120}};
  std::map<std::string, Voter> nodes_;
  std::deque<Packet> network_;
  raft::TimeMs now_ = 0;
  bool isolated_ = false;
  bool interrupt_ = false;
};
}  // namespace

int main(int argc, char** argv) {
  const std::string_view mode = argc == 2 ? argv[1] : "";
  if (mode != "flush" && mode != "queue" && mode != "membership" && mode != "transfer" && mode != "snapshot") {
    std::cerr << "Usage: acknowledge flush|queue|membership|transfer|snapshot\n";
    return 1;
  }

  try {
    Registry().Run(mode);
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
