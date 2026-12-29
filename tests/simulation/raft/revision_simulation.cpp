// Can the old operator still print after the handoff? Lose Alice's reply,
// elect a new leader and let Bob take the press before Alice tries again.

#include <algorithm>
#include <array>
#include <cassert>
#include <map>
#include <random>
#include <utility>

#include "memory_storage.hpp"
#include "quorumkit/raft/driver.hpp"
#include "revision.hpp"

namespace quorumkit::recipes {
namespace {

using quorumkit::raft::test::Disk;
using quorumkit::raft::test::MemoryStorage;

std::string Encode(const Update& request) {
  std::string bytes;
  for (auto number : {request.client, request.sequence, request.expected}) {
    for (int shift = 56; shift >= 0; shift -= 8) {
      bytes.push_back(static_cast<char>(number >> shift));
    }
  }

  bytes += request.value;
  return bytes;
}

std::optional<Update> Decode(std::string_view bytes) {
  if (bytes.size() < 24) {
    return std::nullopt;
  }

  const auto read = [&](std::size_t offset) {
    uint64_t number = 0;
    for (unsigned char byte : bytes.substr(offset, 8)) {
      number = (number << 8) | byte;
    }

    return number;
  };
  return Update{.client = read(0), .sequence = read(8), .expected = read(16), .value = std::string(bytes.substr(24))};
}

class Cluster {
 public:
  explicit Cluster(uint32_t seed) : rng_(seed), seed_(seed) {
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
      Open(i);
    }
  }

  void Run() {
    const auto first = WaitForLeader();
    const Update claim{.client = 4, .sequence = 1, .expected = 0, .value = "Alice"};
    const auto initial = Submit(first, claim);
    assert(initial && initial->changed && initial->current.number == 1);

    FencedResource sink;
    assert(sink.Install(initial->current.number));
    assert(sink.Write(initial->current.number, "proof"));
    Save(first);

    // Lose the reply after the original leader applied the request. The
    // new leader must replay it and return the original receipt on retry.
    Stop(first);
    const auto next = WaitForLeader();
    assert(next != first);
    auto conflict = claim;
    conflict.value = "Carol";
    assert(!Submit(next, conflict));
    conflict = claim;
    conflict.expected = initial->current.number;
    assert(!Submit(next, conflict));
    assert(Submit(next, claim) == initial);

    const Update handoff{.client = 8, .sequence = 1, .expected = 1, .value = "Bob"};
    const auto current = Submit(next, handoff);
    assert(current && current->changed && current->current.number == 2);

    // The press can refuse Alice as soon as it learns Bob's number.
    assert(sink.Install(current->current.number));
    assert(!sink.Install(initial->current.number));
    assert(!sink.Write(initial->current.number, "Alice's cover"));
    assert(sink.Write(current->current.number, "Bob's cover"));
    assert(sink.Value() == "Bob's cover");

    // The snapshot still names Alice. Replay must catch up through the handoff.
    Open(first);
    assert(nodes_[first].cell.Current() == initial->current);
    Wait([&] { return nodes_[first].cell.Current() == current->current; });

    const Update gap{.client = 4, .sequence = 3, .expected = 2, .value = "skipped request"};
    assert(!Submit(next, gap));

    const Update rejected{.client = 4, .sequence = 2, .expected = 0, .value = "stale change"};
    const auto denied = Submit(next, rejected);
    assert(denied && !denied->changed && denied->current == current->current);

    const Update release{.client = 8, .sequence = 2, .expected = 2, .value = ""};
    const auto released = Submit(next, release);
    assert(released && released->changed && released->current.number == 3 && released->current.value.empty());
    assert(sink.Install(released->current.number));
    assert(!sink.Write(current->current.number, "Bob's late copy"));

    // Even a refusal gets a receipt. Retrying after the release must return it.
    assert(Submit(next, rejected) == denied);
    assert(!Submit(next, claim));
    Wait([&] {
      return std::ranges::all_of(nodes_, [&](const auto& node) { return node.cell.Current() == released->current; });
    });
  }

 private:
  struct Saved {
    raft::SnapshotMetadata metadata;
    Cell cell;
  };

  struct Node {
    Disk disk;
    Cell cell;
    std::map<uint64_t, std::optional<Outcome>> outcomes;
    std::optional<Saved> saved;
    std::unique_ptr<raft::Driver> driver;
    uint64_t generation = 0;
  };

  struct Packet {
    raft::TimeMs deliver_at;
    std::size_t sender;
    uint64_t generation;
    raft::OutboundRequest outbound;
  };

  void Open(std::size_t i) {
    auto& node = nodes_.at(i);
    ++node.generation;
    const raft::Startup startup{.find_snapshot =
                                    [&node](std::optional<raft::SnapshotMetadata>& snapshot) {
                                      if (node.saved) {
                                        snapshot = node.saved->metadata;
                                      }

                                      return std::error_code{};
                                    },
                                .prepare = {},
                                .load_snapshot =
                                    [&node](const raft::SnapshotMetadata&) {
                                      node.cell = node.saved->cell;
                                      return std::error_code{};
                                    }};
    std::error_code error;
    node.driver = raft::Driver::Open(
        {.group_id = "cell", .local_peer = peers_.at(i), .initial_voters = {{peers_.begin(), peers_.end()}, {}}},
        {.election_timeout_ms = static_cast<uint32_t>(120 + 80 * i),
         .election_jitter_ms = 24,
         .heartbeat_ms = 20,
         .seed = seed_,
         .send_snapshots = false},
        std::make_unique<MemoryStorage>(node.disk), startup, now_,
        [&node](uint64_t index, const raft::LogEntry& entry) {
          if (entry.kind == raft::EntryKind::kData) {
            const auto request = Decode(entry.data);
            if (!request) {
              return std::make_error_code(std::errc::illegal_byte_sequence);
            }

            node.outcomes.emplace(index, node.cell.Apply(*request));
          }

          return std::error_code{};
        },
        error);
    assert(node.driver && !error);
  }

  void Save(std::size_t i) {
    auto& node = nodes_.at(i);
    assert(!node.driver->SaveSnapshot(now_, [&](const raft::SnapshotMetadata& metadata) {
      node.saved = Saved{.metadata = metadata, .cell = node.cell};
      return raft::SnapshotPublication{.error = {}, .published = true};
    }));
  }

  void Stop(std::size_t i) {
    auto& node = nodes_.at(i);
    node.driver.reset();
    node.cell = {};
    node.outcomes.clear();
  }

  void Collect(std::size_t i) {
    auto& node = nodes_.at(i);
    for (auto& request : node.driver->TakeRequests()) {
      const auto delay = 1 + rng_() % 11;
      network_.push_back(
          {.deliver_at = now_ + delay, .sender = i, .generation = node.generation, .outbound = std::move(request)});
    }
  }

  raft::Reply Deliver(raft::Driver& to, const raft::OutboundRequest& message) const {
    if (const auto* vote = std::get_if<raft::protocol::VoteRequest>(&message.request)) {
      raft::protocol::VoteResponse reply;
      assert(!to.ReceiveVote(now_, *vote, message.token.kind == raft::RequestKind::kPreVote, reply));
      return reply;
    }

    const auto& append = std::get<raft::protocol::AppendRequest>(message.request);
    std::vector<raft::LogEntryView> entries;
    entries.reserve(append.entries.size());
    for (const auto& entry : append.entries) {
      entries.push_back({.term = entry.term,
                         .kind = entry.kind,
                         .data = entry.data,
                         .voters = entry.voters.peers,
                         .old_voters = entry.voters.old_peers});
    }

    raft::protocol::AppendResponse reply;
    assert(!to.ReceiveAppend(now_, append.header, entries, reply));
    return reply;
  }

  void Step() {
    ++now_;
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
      if (auto& driver = nodes_[i].driver) {
        assert(!driver->Tick(now_));
        Collect(i);
      }
    }

    auto pending = std::exchange(network_, {});
    for (auto& packet : pending) {
      if (packet.deliver_at > now_) {
        network_.push_back(std::move(packet));
        continue;
      }

      auto& sender = nodes_[packet.sender];
      if (!sender.driver || packet.generation != sender.generation) {
        continue;
      }

      const auto peer = std::ranges::find(peers_, packet.outbound.token.peer);
      assert(peer != peers_.end());
      const auto target = static_cast<std::size_t>(peer - peers_.begin());
      std::optional<raft::Reply> reply;
      if (auto& driver = nodes_[target].driver) {
        reply = Deliver(*driver, packet.outbound);
        Collect(target);
      }

      assert(!sender.driver->Complete(now_, packet.outbound.token, reply ? &*reply : nullptr));
      Collect(packet.sender);
    }
  }

  template <typename Condition>
  void Wait(Condition ready) {
    const auto end = now_ + 3000;
    while (!ready()) {
      assert(now_ < end);
      Step();
    }
  }

  raft::ReplicaView View(std::size_t i) const {
    raft::ReplicaView view;
    assert(!nodes_[i].driver->GetView(view));
    return view;
  }

  std::size_t WaitForLeader() {
    std::size_t leader = 0;
    Wait([&] {
      for (std::size_t i = 0; i < nodes_.size(); ++i) {
        if (nodes_[i].driver && View(i).leader_ready) {
          leader = i;
          return true;
        }
      }

      return false;
    });
    return leader;
  }

  std::optional<Outcome> Submit(std::size_t i, const Update& request) {
    auto& node = nodes_[i];
    raft::LogPosition position;
    assert(!node.driver->Submit(now_, View(i).term, Encode(request), position));
    Collect(i);
    Wait([&] { return node.outcomes.contains(position.index); });
    return node.outcomes.at(position.index);
  }

  const std::array<std::string, 3> peers_{"a", "b", "c"};
  std::array<Node, 3> nodes_;
  std::vector<Packet> network_;
  std::mt19937 rng_;
  uint32_t seed_;
  raft::TimeMs now_ = 0;
};

}  // namespace
}  // namespace quorumkit::recipes

int main() {
  for (uint32_t seed : {1, 7, 21, 42, 100, 1729}) {
    quorumkit::recipes::Cluster(seed).Run();
  }
}
