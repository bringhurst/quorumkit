#include <cassert>
#include <utility>

#include "memory_storage.hpp"
#include "quorumkit/driver.hpp"

namespace quorumkit::test {
namespace {

const VoterConfiguration kVoters{.peers = {"a", "b", "c"}, .old_peers = {}};

std::unique_ptr<Driver> Open(Disk& disk, const std::string& peer) {
  const ReplicaConfig config{.group_id = "g", .local_peer = peer, .initial_voters = kVoters};
  const DriverOptions timing{.election_timeout_ms = 40, .election_jitter_ms = 0, .heartbeat_ms = 10};
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };

  std::error_code ec;
  auto driver = Driver::Open(config, timing, std::make_unique<MemoryStorage>(disk), {}, 0, apply, ec);
  assert(driver && !ec);

  return driver;
}

void RejectUnreadableSnapshotBoundary() {
  Disk disk;
  disk.term_vote.term = 1;
  disk.log = {{.term = 1, .kind = EntryKind::kNoOp, .data = {}, .voters = {}},
              {.term = 1, .kind = EntryKind::kData, .data = "value", .voters = {}}};

  auto follower = Open(disk, "c");
  const protocol::SnapshotRequest offer{.route = {.group = "g", .from = "a", .to = "c"},
                                        .term = 1,
                                        .snapshot = {.position = {.term = 1, .index = 1}, .voters = kVoters}};

  SnapshotAdmission admission;
  const auto ok = [] { return std::error_code{}; };
  assert(!follower->BeginSnapshotInstall(1, offer, ok, admission));

  bool published = false;
  const auto publish = [&] {
    published = true;
    return std::error_code{};
  };

  const StagedInstall stage{.verify = [](const SnapshotMetadata&) { return std::error_code{}; },
                            .actions = {.publish = publish, .load = ok}};

  disk.unreadable_term = 1;
  protocol::SnapshotResponse reply{};
  const auto ec = follower->CompleteSnapshotInstall(2, std::get<uint64_t>(admission), &stage, reply);
  assert(ec == std::errc::illegal_byte_sequence);
  assert(!published && !reply.success);
  assert(disk.first == 1 && disk.log.size() == 2 && disk.log.back().data == "value");

  ReplicaView view;
  assert(follower->GetView(view) == ec);
}

// Deliver one request and report the other peer as unreachable.
OutboundRequest SendOnlyTo(Driver& leader, TimeMs now, std::string_view peer) {
  auto requests = leader.TakeRequests();
  assert(requests.size() == 2);

  if (requests.front().token.peer != peer) {
    std::swap(requests.front(), requests.back());
  }

  assert(requests.front().token.peer == peer);
  assert(!leader.Complete(now, requests.back().token, nullptr));

  return std::move(requests.front());
}

protocol::AppendResponse Receive(Driver& follower, TimeMs now, const OutboundRequest& sent) {
  AppendWrite write;
  assert(!follower.PrepareAppend(now, std::get<protocol::AppendRequest>(sent.request), write));

  protocol::AppendResponse response;
  assert(!follower.CompleteAppend(now, std::move(write).Run(), response));

  return response;
}

void RetryAfterFollowerCompaction() {
  Disk a, b, c;
  auto leader = Open(a, "a");
  auto voter = Open(b, "b");
  auto follower = Open(c, "c");

  // A and B elect A and commit the opening no-op at index 1.
  assert(!leader->Tick(40));
  for (const bool pre_vote : {true, false}) {
    const auto request = SendOnlyTo(*leader, 40, "b");
    protocol::VoteResponse vote;
    assert(!voter->ReceiveVote(40, std::get<protocol::VoteRequest>(request.request), pre_vote, vote));
    assert(vote.granted);

    const Reply reply = vote;
    assert(!leader->Complete(40, request.token, &reply));
  }

  const auto opening = SendOnlyTo(*leader, 40, "b");
  const Reply ack = Receive(*voter, 40, opening);
  assert(!leader->Complete(40, opening.token, &ack));
  assert(leader->AppliedIndex() == 1);

  // C applies index 1 and takes a snapshot. A loses C's reply.
  assert(!leader->Tick(50));
  const auto catchup = SendOnlyTo(*leader, 50, "c");
  assert(Receive(*follower, 50, catchup).success);
  assert(follower->AppliedIndex() == 1);

  const auto capture = [](const SnapshotMetadata&) { return SnapshotPublication{.error = {}, .published = true}; };
  assert(!follower->SaveSnapshot(50, capture));
  assert(!leader->Complete(50, catchup.token, nullptr));

  // A still probes from index 0. C can only check positions from index 1.
  ReadQuorum read;
  assert(!leader->BeginReadQuorum(51, 1, read));
  const auto probe = SendOnlyTo(*leader, 51, "c");
  assert(std::get<protocol::AppendRequest>(probe.request).header.previous.index == 0);

  const auto rejection = Receive(*follower, 51, probe);
  assert(!rejection.success && rejection.conflict_start);
  assert(rejection.conflict_start->index == 1 && rejection.conflict_start->term == 1);

  const Reply hint = rejection;
  assert(!leader->Complete(51, probe.token, &hint));
  assert(leader->CheckReadQuorum(read) == std::errc::resource_unavailable_try_again);

  // A needs C to acknowledge the next write while B is offline.
  LogPosition position;
  assert(!leader->Submit(52, 1, "value", position));
  const auto retry = SendOnlyTo(*leader, 52, "c");
  const auto& append = std::get<protocol::AppendRequest>(retry.request);
  assert(append.header.previous.index == 1 && append.header.previous.term == 1);
  assert(append.entries.size() == 1 && append.entries.front().data == "value");
  assert(leader->AppliedIndex() == 1);

  const Reply accepted = Receive(*follower, 52, retry);
  assert(!leader->Complete(52, retry.token, &accepted));
  assert(leader->AppliedIndex() == position.index);
  assert(!leader->CheckReadQuorum(read));
}

}  // namespace
}  // namespace quorumkit::test

int main() {
  quorumkit::test::RejectUnreadableSnapshotBoundary();
  quorumkit::test::RetryAfterFollowerCompaction();
}
