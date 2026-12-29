#include <array>
#include <cassert>
#include <iostream>
#include <map>
#include <sstream>
#include <string>

#include "memory_storage.hpp"
#include "quorumkit/raft/driver.hpp"

// Which metadata survived the election? Give the district only the journal
// applied by a ready leader. Read it through a fresh barrier after a crash.
namespace quorumkit::raft::test {

struct Image {
  SnapshotMetadata metadata;
  std::string journal;
};

struct Voter {
  Disk disk;
  std::optional<Image> image;
  std::string journal;
  std::unique_ptr<Driver> driver;

  ReplicaView View() const {
    ReplicaView view;
    assert(!driver->GetView(view));
    return view;
  }
};

class Group {
 public:
  explicit Group(std::string name) : name_(std::move(name)) {
    // The coordinator uses a separate third voter. It can fail while
    // host C has no links to the neighboring metadata groups.
    if (name_ == "7" || name_ == "13") {
      peers_.back() = "m";
    }

    for (const auto& peer : peers_) {
      Open(peer);
    }
  }

  void Isolate(bool cut) { cut_ = cut; }

  void Execute(const std::string& verb, const std::string& entry) {
    auto peer = Leader();
    if (verb == "crash") {
      Stop(peer);
      peer = Leader();
    }

    auto& voter = voters_.at(peer);
    if (verb == "put") {
      LogPosition position;
      assert(!entry.empty());
      assert(!voter.driver->Submit(now_, voter.View().term, entry, position));
      Wait([&] { return voter.driver->AppliedIndex() >= position.index; });
    } else {
      ReadBarrier barrier;
      assert(!voter.driver->AppendReadBarrier(now_, voter.View().term, barrier));
      Wait([&] { return !voter.driver->CheckReadBarrier(barrier); });
    }

    if (verb == "snapshot") {
      assert(!voter.driver->SaveSnapshot(now_, [&](const SnapshotMetadata& metadata) {
        voter.image = Image{metadata, voter.journal};
        return SnapshotPublication{.error = {}, .published = true};
      }));

      Stop(peer);
      Open(peer);
      assert(voter.journal == voter.image->journal);
    }

    std::cout << peer << ' ' << voter.View().term << ' ' << voter.journal << std::endl;
  }

 private:
  void Open(const std::string& peer) {
    auto& voter = voters_[peer];
    const Startup startup{.find_snapshot =
                              [&voter](std::optional<SnapshotMetadata>& saved) {
                                if (voter.image) {
                                  saved = voter.image->metadata;
                                }
                                return std::error_code{};
                              },
                          .prepare = {},
                          .load_snapshot =
                              [&voter](const SnapshotMetadata&) {
                                voter.journal = voter.image->journal;
                                return std::error_code{};
                              }};

    const uint32_t timeout = peer == "a" ? 80 : peer == "b" ? 140 : 200;
    std::error_code error;
    voter.driver = Driver::Open(
        {.group_id = name_, .local_peer = peer, .initial_voters = {{peers_.begin(), peers_.end()}, {}}},
        {.election_timeout_ms = timeout, .election_jitter_ms = 0, .heartbeat_ms = 10, .send_snapshots = false},
        std::make_unique<MemoryStorage>(voter.disk), startup, now_,
        [&voter](uint64_t, const LogEntry& entry) {
          if (entry.kind == EntryKind::kData) {
            if (!voter.journal.empty()) {
              voter.journal += '|';
            }
            voter.journal += entry.data;
          }
          return std::error_code{};
        },
        error);
    assert(voter.driver && !error);
  }

  void Stop(const std::string& peer) {
    auto& voter = voters_.at(peer);
    voter.driver.reset();
    voter.journal.clear();
  }

  Reply Deliver(Driver& target, const OutboundRequest& packet) const {
    if (const auto* vote = std::get_if<protocol::VoteRequest>(&packet.request)) {
      protocol::VoteResponse reply;
      assert(!target.ReceiveVote(now_, *vote, packet.token.kind == RequestKind::kPreVote, reply));
      return reply;
    }

    const auto& append = std::get<protocol::AppendRequest>(packet.request);
    std::vector<LogEntryView> records;
    for (const auto& entry : append.entries) {
      records.push_back({.term = entry.term,
                         .kind = entry.kind,
                         .data = entry.data,
                         .voters = entry.voters.peers,
                         .old_voters = entry.voters.old_peers});
    }

    protocol::AppendResponse reply;
    assert(!target.ReceiveAppend(now_, append.header, records, reply));
    return reply;
  }

  void Step() {
    ++now_;
    for (auto& [peer, voter] : voters_) {
      if (!voter.driver) {
        continue;
      }

      assert(!voter.driver->Tick(now_));
      for (const auto& packet : voter.driver->TakeRequests()) {
        const auto& other = packet.token.peer;
        auto& target = voters_.at(other);
        std::optional<Reply> reply;
        if (target.driver && !(cut_ && (peer == "c" || other == "c"))) {
          reply = Deliver(*target.driver, packet);
        }
        assert(!voter.driver->Complete(now_, packet.token, reply ? &*reply : nullptr));
      }
    }
  }

  template <typename Ready>
  void Wait(Ready ready) {
    const auto end = now_ + 3000;
    while (!ready()) {
      assert(now_ < end);
      Step();
    }
  }

  std::string Leader() {
    std::string result;
    Wait([&] {
      for (const auto& [peer, voter] : voters_) {
        if (voter.driver && !(cut_ && peer == "c") && voter.View().leader_ready) {
          result = peer;
          return true;
        }
      }
      return false;
    });
    return result;
  }

  std::string name_;
  std::array<std::string, 3> peers_{"a", "b", "c"};
  std::map<std::string, Voter> voters_;
  TimeMs now_ = 0;
  bool cut_ = false;
};

}  // namespace quorumkit::raft::test

int main() {
  std::map<std::string, quorumkit::raft::test::Group> groups;
  for (const auto* name : {"7", "8", "9", "10", "11", "12", "13"}) {
    groups.try_emplace(name, name);
  }

  std::string line;
  while (std::getline(std::cin, line) && line != "end") {
    std::istringstream request(line);
    std::string verb, group, entry;
    assert(request >> verb >> group);
    std::getline(request >> std::ws, entry);

    if (verb == "cut" || verb == "heal") {
      for (auto& [name, cluster] : groups) {
        cluster.Isolate(verb == "cut");
      }
    } else {
      assert(verb == "put" || verb == "read" || verb == "crash" || verb == "snapshot");
    }
    groups.at(group).Execute(verb, entry);
  }
}
