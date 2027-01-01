#include "driver_fixture.hpp"

namespace quorumkit::raft::test {
namespace {

const VoterConfiguration kVoters{.peers = {"a", "b", "c"}, .old_peers = {}};

std::unique_ptr<Driver> Open(Disk& disk, const std::string& peer) {
  const ReplicaConfig config{.group_id = "g", .local_peer = peer, .initial_voters = kVoters};
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };

  std::error_code ec;
  auto driver = Driver::Open(config, kTiming, std::make_unique<MemoryStorage>(disk), {}, 0, apply, ec);
  assert(driver && !ec);

  return driver;
}

// The last entry fits on disk. A snapshot through that entry would
// need a first index one past the largest signed index on reopen.
void LastSnapshotCut() {
  Disk disk;
  disk.term_vote.term = 1;
  disk.first = INT64_MAX - 1;
  SnapshotMetadata image{.position = {1, INT64_MAX - 2}, .voters = Config({"a"}).initial_voters};
  unsigned loads = 0;
  const Startup startup{.find_snapshot =
                            [&](auto& found) {
                              found = image;
                              return std::error_code{};
                            },
                        .prepare = {},
                        .load_snapshot =
                            [&](const auto&) {
                              ++loads;
                              return std::error_code{};
                            }};
  std::error_code ec;
  const auto open = [&] {
    return Driver::Open(
        Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), startup, 0,
        [](auto, const auto&) { return std::error_code{}; }, ec);
  };

  unsigned captures = 0;
  const auto save = [&](const SnapshotMetadata& next) {
    ++captures;
    image = next;
    return SnapshotPublication{.error = {}, .published = true};
  };
  auto driver = open();
  assert(driver && !ec && loads == 1);
  assert(driver->SaveSnapshot(0, save) == std::errc::invalid_argument);

  // Reject an unusable offer before staging files or changing the term.
  const protocol::SnapshotRequest offer{.route = {.group = "g", .from = "b", .to = "a"},
                                        .term = 5,
                                        .snapshot = {.position = {5, INT64_MAX}, .voters = kVoters}};
  SnapshotAdmission admission;
  const auto prepare = [] {
    assert(false);
    return std::error_code{};
  };
  assert(driver->BeginSnapshotInstall(1, offer, prepare, admission) == std::errc::invalid_argument);
  assert(disk.term_vote.term == 1);

  assert(!driver->Tick(40));
  assert(!driver->SaveSnapshot(41, save));
  assert(captures == 1 && image.position.index == INT64_MAX - 1 && disk.first == INT64_MAX);

  LogPosition fee{};
  assert(!driver->Submit(42, 2, "7", fee) && fee.index == INT64_MAX);
  assert(driver->SaveSnapshot(43, save) == std::errc::invalid_argument);
  SnapshotCut cut;
  assert(driver->PrepareSnapshot(44, cut) == std::errc::invalid_argument);
  assert(captures == 1 && disk.first == INT64_MAX && disk.log.size() == 1);
  assert(!driver->CheckApplied("g", fee));
  std::optional<AppliedData> entry;
  assert(!driver->ReadAppliedData(fee.index, entry) && entry && entry->data == "7");

  // Reopen the prior cut. The fee stays on disk until the driver has
  // commit evidence for the suffix again.
  driver.reset();
  driver = open();
  assert(driver && !ec && loads == 2 && driver->AppliedIndex() == INT64_MAX - 1);
  assert(disk.log.size() == 1 && disk.log.front().term == fee.term && disk.log.front().data == "7");

  driver.reset();
  image.position = fee;
  assert(!open() && ec == std::errc::invalid_argument && loads == 2);
  assert(disk.first == INT64_MAX && disk.log.size() == 1 && disk.log.front().data == "7");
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
  InstallProgress progress;
  const auto ec = follower->CompleteSnapshotInstall(2, std::get<uint64_t>(admission), &stage, reply, &progress);
  assert(progress.suffix == InstallProgress::Suffix::kUndecided && !progress.cut.index);
  assert(ec == std::errc::illegal_byte_sequence);
  assert(!published && !reply.success);
  assert(disk.first == 1 && disk.log.size() == 2 && disk.log.back().data == "value");

  ReplicaView view;
  assert(follower->GetView(view) == ec);
}

// Interrupt the install on either side of the first-index change. A
// failed load can leave a complete image as the only source of the fee.
void InterruptedInstall(bool load) {
  Disk disk;
  auto follower = Open(disk, "c");
  const protocol::SnapshotRequest offer{.route = {.group = "g", .from = "a", .to = "c"},
                                        .term = 2,
                                        .snapshot = {.position = {.term = 1, .index = 2}, .voters = kVoters}};
  SnapshotAdmission admission;
  assert(!follower->BeginSnapshotInstall(1, offer, [] { return std::error_code{}; }, admission));

  struct Lost {};
  bool published = false;
  const StagedInstall stage{.verify = [](const auto&) { return std::error_code{}; },
                            .actions = {.publish =
                                            [&] {
                                              published = true;
                                              if (!load) throw Lost{};
                                              return std::error_code{};
                                            },
                                        .load = []() -> std::error_code { throw Lost{}; }}};
  protocol::SnapshotResponse reply{};
  try {
    (void)follower->CompleteSnapshotInstall(2, std::get<uint64_t>(admission), &stage, reply);
    assert(false);
  } catch (const Lost&) {
  }

  assert(published && !reply.success && disk.term_vote.term == 2);
  assert(disk.first == (load ? 3u : 1u));
  ReplicaView view;
  assert(follower->GetView(view) == std::errc::io_error);
  assert(follower->TakeRequests().empty());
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

void RestoreBeforeTraffic() {
  Disk disk;
  disk.term_vote.term = 4;
  disk.log = {{.term = 3, .kind = EntryKind::kNoOp, .data = {}, .voters = {}},
              {.term = 4, .kind = EntryKind::kData, .data = "committed", .voters = {}},
              {.term = 4, .kind = EntryKind::kData, .data = "uncommitted", .voters = {}}};
  std::vector<int> order;
  Startup startup{.find_snapshot =
                      [&](std::optional<SnapshotMetadata>& snapshot) {
                        order.push_back(1);
                        snapshot =
                            SnapshotMetadata{.position = {.term = 3, .index = 1}, .voters = Config().initial_voters};
                        return std::error_code{};
                      },
                  .prepare =
                      [&] {
                        order.push_back(2);
                        return std::error_code{};
                      },
                  .load_snapshot =
                      [&](const SnapshotMetadata& snapshot) {
                        order.push_back(3);
                        assert(snapshot.position.index == 1 && snapshot.position.term == 3);
                        return std::error_code{};
                      }};
  unsigned applies = 0;
  const auto apply = [&](uint64_t index, const LogEntry& entry) {
    ++applies;
    assert(index == 2 && entry.data == "committed");
    return std::error_code{};
  };
  std::error_code ec;
  auto driver = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), startup, 0, apply, ec);
  assert(driver && !ec && (order == std::vector{1, 2, 3}));
  assert(driver->AppliedIndex() == 1 && applies == 0 && driver->TakeRequests().empty());
  ReplicaView view;
  assert(!driver->GetView(view) && view.snapshot.term == 3 && view.snapshot.index == 1);

  protocol::AppendResponse reply;
  protocol::AppendHeader append{.route = {.group = "g", .from = "b", .to = "a"},
                                .term = 4,
                                .previous = {.term = 2, .index = 1},
                                .leader_commit = 2};
  assert(!driver->ReceiveAppend(1, append, {}, reply) && !reply.success && reply.conflict_start);
  assert(reply.conflict_start->index == 1 && reply.conflict_start->term == 3);
  assert(applies == 0 && driver->AppliedIndex() == 1);

  append.previous = {.term = 4, .index = 3};
  assert(!driver->ReceiveAppend(1, append, {}, reply));
  assert(reply.success && reply.last_index == 3 && driver->AppliedIndex() == 2 && applies == 1);
  assert(!driver->GetView(view) && view.applied == 2 && view.snapshot.index == 1);

  driver.reset();
  startup.load_snapshot = {};
  order.clear();
  assert(!Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), startup, 2, apply, ec));
  assert(ec == std::errc::invalid_argument && order == std::vector{1});
}

// B holds one of two slots. Lose C's reply. D must get the other slot
// and keep receiving appends while B and E wait for their images.
void RotateOffers() {
  Disk disk;
  auto timing = kTiming;
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };
  std::error_code error;
  timing.max_snapshot_flights = 0;
  assert(!Driver::Open(Config({"a"}), timing, std::make_unique<MemoryStorage>(disk), {}, 0, apply, error));
  assert(error == std::errc::invalid_argument);

  timing.max_snapshot_flights = 2;
  auto driver = Driver::Open(Config({"a"}), timing, std::make_unique<MemoryStorage>(disk), {}, 0, apply, error);
  assert(driver && !error && !driver->Tick(40));
  assert(!driver->SaveSnapshot(40, [](const auto&) { return SnapshotPublication{.error = {}, .published = true}; }));
  LogPosition fee;
  assert(!driver->Submit(40, 1, "7", fee) && driver->AppliedIndex() == fee.index);

  MembershipRead read;
  MembershipView view;
  assert(!driver->BeginMembershipRead(40, 1, read) && !driver->CheckMembershipRead(read, view));
  assert(!driver->ChangeVoters(40, view, {"a", "b", "c", "d", "e"}));

  const Reply missing = protocol::AppendResponse{.term = 1, .success = false, .last_index = 0};
  const auto probes = driver->TakeRequests();
  assert(probes.size() == 4);
  for (const auto& probe : probes) {
    assert(probe.token.kind == RequestKind::kAppend && !driver->Complete(41, probe.token, &missing));
  }

  assert(!driver->Tick(50));
  const auto first = driver->TakeRequests();
  assert(first.size() == 2 && first[0].token.peer == "b" && first[1].token.peer == "c");
  assert(first[0].token.kind == RequestKind::kSnapshot && first[1].token.kind == RequestKind::kSnapshot);
  assert(!driver->Complete(51, first[1].token, nullptr));
  assert(!driver->Tick(60));
  const auto next = driver->TakeRequests();
  assert(next.size() == 1 && next[0].token.peer == "d" && next[0].token.kind == RequestKind::kSnapshot);

  // C's late success has no ticket. D's current success lets the
  // leader send the fee that follows the cut on the next heartbeat.
  const Reply installed = protocol::SnapshotResponse{.term = 1, .success = true};
  assert(!driver->Complete(61, first[1].token, &installed));
  assert(!driver->Complete(61, next[0].token, &installed));
  assert(!driver->Tick(70));
  const auto mixed = driver->TakeRequests();
  assert(mixed.size() == 2);
  assert(mixed[0].token.peer == "d" && mixed[0].token.kind == RequestKind::kAppend);
  assert(mixed[1].token.peer == "e" && mixed[1].token.kind == RequestKind::kSnapshot);
  const auto& append = std::get<protocol::AppendRequest>(mixed[0].request);
  assert(append.header.previous.index + 1 == fee.index && append.entries.size() == 1);
  assert(append.entries.front().data == "7");
}

void CheckQuorumAfterSlowSnapshot(TimeMs poll_delay, bool learner_replies) {
  Disk disk;
  disk.term_vote.term = 2;
  disk.first = 5;
  auto timing = kTiming;
  timing.send_snapshots = true;
  timing.voter_catchup_margin = 1000;
  const auto config = Config({"a"});
  const Startup startup{.find_snapshot =
                            [&](std::optional<SnapshotMetadata>& snapshot) {
                              snapshot = SnapshotMetadata{.position = {.term = 2, .index = 4},
                                                          .voters = config.initial_voters};
                              return std::error_code{};
                            },
                        .prepare = {},
                        .load_snapshot = [](const SnapshotMetadata&) { return std::error_code{}; }};
  std::error_code ec;
  auto driver = Driver::Open(
      config, timing, std::make_unique<MemoryStorage>(disk), startup, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  MembershipRead read;
  MembershipView voters;
  assert(!driver->BeginMembershipRead(40, 3, read));
  assert(!driver->CheckMembershipRead(read, voters) && voters.configuration_index == 4);

  SnapshotCut cut;
  assert(!driver->PrepareSnapshot(40, cut));
  assert(!driver->ChangeVoters(40, voters, {"a", "b"}));

  const auto take = [&](RequestKind kind) {
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.peer == "b" && requests.front().token.kind == kind);
    return requests.front().token;
  };
  const Reply mismatch = protocol::AppendResponse{.term = 3, .success = false, .last_index = 0};
  assert(!driver->Complete(41, take(RequestKind::kAppend), &mismatch));
  assert(!driver->Tick(50));
  const auto snapshot = take(RequestKind::kSnapshot);

  // The old quorum stays up while the snapshot is in flight. Install
  // completes on the next quorum deadline with an old send timestamp.
  assert(!driver->Tick(80) && !driver->Tick(90));
  const Reply installed = protocol::SnapshotResponse{.term = 3, .success = true};
  assert(!driver->Complete(100, snapshot, &installed));
  ReplicaView view;
  assert(!driver->GetView(view) && view.role == Role::kLeader && !view.voters.old_peers.empty());
  assert(driver->NextDeadline() == 100);

  // The host may finish the joint write after the old deadline.
  // Start the check window when appends can go out under the new voters.
  const auto poll = 100 + poll_delay;
  assert(!driver->Tick(poll));
  assert(!driver->GetView(view) && view.role == Role::kLeader && view.applied == 5);
  const auto joint = take(RequestKind::kAppend);
  if (!learner_replies) {
    assert(!driver->Complete(poll + 39, snapshot, &installed));
    assert(!driver->GetView(view) && view.role == Role::kLeader);
    assert(!driver->Tick(poll + 40));
    assert(!driver->GetView(view) && view.role == Role::kFollower && view.applied == 5);
    return;
  }

  const Reply joint_reply = protocol::AppendResponse{.term = 3, .success = true, .last_index = 6};
  assert(!driver->Complete(poll + 1, joint, &joint_reply));
  assert(!driver->Tick(poll + 10));
  const Reply final_reply = protocol::AppendResponse{.term = 3, .success = true, .last_index = 7};
  assert(!driver->Complete(poll + 11, take(RequestKind::kAppend), &final_reply));
  assert(!driver->GetView(view) && view.role == Role::kLeader && view.applied == 7 && !view.changing_voters);
  assert((view.voters.peers == std::vector<std::string>{"a", "b"}));

  // The local writer froze the opening entry before B joined. Keep both
  // configuration changes in the suffix when that writer catches up.
  assert(!driver->PublishSnapshot(poll + 12, cut, [&](const SnapshotMetadata& image) {
    assert(image.position.index == 5 && image.voters.peers == config.initial_voters.peers);
    assert(image.voters.old_peers.empty());
    return SnapshotPublication{.error = {}, .published = true};
  }));
  assert(!driver->GetView(view) && view.configuration_index == 7 && view.snapshot.index == 5);
  assert((view.voters.peers == std::vector<std::string>{"a", "b"}));
  assert(disk.first == 6 && disk.log.size() == 2);
}

void IgnoreSnapshotDownloadFromClosedDriver() {
  Disk disk;
  const auto open = [&](TimeMs now) {
    std::error_code ec;
    auto driver = Driver::Open(
        Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, now,
        [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
    assert(driver && !ec);
    return driver;
  };

  const protocol::SnapshotRequest offer{
      .route = {.group = "g", .from = "b", .to = "a"},
      .term = 2,
      .snapshot = {.position = {.term = 2, .index = 3}, .voters = Config().initial_voters}};
  const auto begin = [&](Driver& driver, TimeMs now) {
    SnapshotAdmission admission;
    assert(!driver.BeginSnapshotInstall(now, offer, [] { return std::error_code{}; }, admission));
    return std::get<uint64_t>(admission);
  };

  auto driver = open(0);
  const auto old = begin(*driver, 1);
  driver.reset();
  driver = open(2);
  const auto current = begin(*driver, 3);

  protocol::SnapshotResponse reply;
  assert(!driver->CompleteSnapshotInstall(4, old, nullptr, reply) && !reply.success);

  bool published = false;
  bool loaded = false;
  const StagedInstall stage{.verify =
                                [&](const auto& expected) {
                                  assert(expected.position.index == 3 && expected.position.term == 2);
                                  assert(expected.voters.peers == offer.snapshot.voters.peers);
                                  return std::error_code{};
                                },
                            .actions = {.publish =
                                            [&] {
                                              published = true;
                                              return std::error_code{};
                                            },
                                        .load =
                                            [&] {
                                              assert(published);
                                              loaded = true;
                                              return std::error_code{};
                                            }}};
  InstallProgress progress;
  assert(!driver->CompleteSnapshotInstall(5, current, &stage, reply, &progress) && reply.success);
  assert(published && loaded && driver->AppliedIndex() == 3);
  assert(progress.suffix == InstallProgress::Suffix::kDiscard && progress.cut.index == 3);
  assert(progress.through == InstallProgress::Step::kLoadReturned && progress.first_index == 1);

  // A duplicate ticket cannot inherit the observations from its first use.
  assert(!driver->CompleteSnapshotInstall(6, current, &stage, reply, &progress) && !reply.success);
  assert(progress.suffix == InstallProgress::Suffix::kUndecided && !progress.cut.index);
  assert(progress.through == InstallProgress::Step::kNone && !progress.first_index);
}

void ReopenAfterSecondSnapshotLoadFailure() {
  Disk disk;
  disk.term_vote.term = 2;
  disk.log = {{.term = 1, .kind = EntryKind::kData, .data = "one", .voters = {}},
              {.term = 2, .kind = EntryKind::kData, .data = "two", .voters = {}},
              {.term = 2, .kind = EntryKind::kData, .data = "three", .voters = {}},
              {.term = 2, .kind = EntryKind::kData, .data = "old four", .voters = {}}};
  std::optional<SnapshotMetadata> published;
  std::vector<std::string> state;
  const Startup startup{.find_snapshot =
                            [&](std::optional<SnapshotMetadata>& snapshot) {
                              snapshot = published;
                              return std::error_code{};
                            },
                        .prepare = {},
                        .load_snapshot =
                            [&](const SnapshotMetadata& snapshot) {
                              assert(snapshot.position.index == 4 && snapshot.position.term == 3);
                              state = {"one", "two", "three", "new four"};
                              return std::error_code{};
                            }};
  const auto open = [&](TimeMs now) {
    std::error_code ec;
    auto driver = Driver::Open(
        Config(), kTiming, std::make_unique<MemoryStorage>(disk), startup, now,
        [&](uint64_t index, const LogEntry& entry) {
          assert(index == state.size() + 1);
          state.push_back(entry.data);
          return std::error_code{};
        },
        ec);
    assert(driver && !ec);
    return driver;
  };
  auto driver = open(0);
  const std::error_code load_error = std::make_error_code(std::errc::io_error);
  InstallProgress progress;
  const auto install = [&](TimeMs now, const SnapshotMetadata& image, bool fail, protocol::SnapshotResponse& reply) {
    const protocol::SnapshotRequest offer{
        .route = {.group = "g", .from = "b", .to = "a"}, .term = image.position.term, .snapshot = image};
    SnapshotAdmission admission;
    assert(!driver->BeginSnapshotInstall(now, offer, [] { return std::error_code{}; }, admission));

    const StagedInstall stage{.verify =
                                  [&](const SnapshotMetadata& expected) {
                                    assert(expected.position.index == image.position.index);
                                    assert(expected.position.term == image.position.term);
                                    assert(expected.voters.peers == image.voters.peers);
                                    return std::error_code{};
                                  },
                              .actions = {.publish =
                                              [&] {
                                                published = image;
                                                return std::error_code{};
                                              },
                                          .load =
                                              [&] {
                                                assert(disk.first == image.position.index + 1);
                                                state = {"one", "two"};
                                                return fail ? load_error : std::error_code{};
                                              }}};
    return driver->CompleteSnapshotInstall(now, std::get<uint64_t>(admission), &stage, reply, &progress);
  };

  protocol::SnapshotResponse reply;
  const SnapshotMetadata first{.position = {.term = 2, .index = 2}, .voters = Config().initial_voters};
  assert(!install(1, first, false, reply) && reply.success);
  assert(progress.suffix == InstallProgress::Suffix::kKeep && progress.first_index == 1);
  assert(progress.through == InstallProgress::Step::kLoadReturned && progress.cut.index == 2);
  assert(disk.log.size() == 2 && driver->AppliedIndex() == 2);

  protocol::AppendResponse append_reply;
  protocol::AppendHeader append{.route = {.group = "g", .from = "b", .to = "a"},
                                .term = 2,
                                .previous = {.term = 2, .index = 3},
                                .leader_commit = 3};
  assert(!driver->ReceiveAppend(2, append, {}, append_reply) && append_reply.success);
  assert(state == (std::vector<std::string>{"one", "two", "three"}));

  const SnapshotMetadata second{.position = {.term = 3, .index = 4}, .voters = Config({"b", "c"}).initial_voters};
  reply = {.term = 99, .success = false};
  assert(install(3, second, true, reply) == load_error);
  assert(progress.suffix == InstallProgress::Suffix::kDiscard && progress.first_index == 3);
  assert(progress.through == InstallProgress::Step::kCompacted && progress.cut.index == 4);
  assert(reply.term == 99 && !reply.success);
  assert(disk.log.empty() && disk.term_vote.term == 3);
  ReplicaView view;
  assert(driver->GetView(view) == load_error && driver->TakeRequests().empty());
  driver.reset();

  driver = open(4);
  assert(!driver->GetView(view) && view.committed == 4 && view.applied == 4);
  assert(view.voters.peers == second.voters.peers && view.voters.old_peers.empty());
  append.term = 3;
  append.previous = second.position;
  append.leader_commit = 5;
  const LogEntryView entry{.term = 3, .kind = EntryKind::kData, .data = "five", .voters = {}};
  assert(!driver->ReceiveAppend(5, append, std::span{&entry, 1}, append_reply) && append_reply.success);
  assert(state == (std::vector<std::string>{"one", "two", "three", "new four", "five"}));
}

// The old disk holds two uncommitted fees. A new leader replaces the
// suffix before committing it. Only the surviving old record has an
// unknown application age. A fresh record can start at clock tick zero.
void OldestChange(bool keep_first) {
  Disk disk;
  disk.term_vote = {.term = 1, .voted_for = "b"};
  disk.log = {{.term = 1, .kind = EntryKind::kData, .data = "7", .voters = {}},
              {.term = 1, .kind = EntryKind::kData, .data = "2", .voters = {}}};
  std::error_code ec;
  auto driver = Driver::Open(
      Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, LogEntry) { return std::error_code{}; }, ec);
  LogUsage usage;
  assert(driver && !ec && !driver->GetLogUsage(usage) && !usage.changes && usage.waiting.entries == 2);

  const LogPosition previous = keep_first ? LogPosition{1, 1} : LogPosition{};
  protocol::AppendHeader append{.route = {.group = "g", .from = "b", .to = "a"},
                                .term = 2,
                                .previous = previous,
                                .leader_commit = previous.index + 1};
  protocol::AppendResponse reply;
  const LogEntryView fee{.term = 2, .kind = EntryKind::kData, .data = "9"};
  assert(!driver->ReceiveAppend(0, append, {&fee, 1}, reply) && reply.success);
  assert(!driver->GetLogUsage(usage) && usage.changes.value().latest_index == append.leader_commit);
  const auto oldest = keep_first ? std::optional<TimeMs>{} : std::optional<TimeMs>{0};
  assert(usage.changes->oldest_ms == oldest);

  // The replacement starts at tick zero. A surviving fee has no clock
  // from this open. Ask for an early cut instead of guessing its age.
  const SnapshotPolicy policy{.max_log_bytes = 52, .max_age_ms = 10, .min_gap = 5};
  SnapshotPlan plan;
  using Action = SnapshotPlan::Action;
  const auto timer = driver->NextDeadline();
  assert(!driver->PlanSnapshot(9, policy, SnapshotCheck::kRoutine, plan));
  assert(plan.usage.applied == usage.applied && plan.Due() == keep_first);
  assert(plan.action == (keep_first ? Action::kRecovered : Action::kMissingBytes));
  assert(plan.deadline_ms == (keep_first ? std::nullopt : std::optional<TimeMs>{10}));
  assert(!driver->PlanSnapshot(10, policy, SnapshotCheck::kRoutine, plan));
  assert(plan.Due() && plan.action == (keep_first ? Action::kRecovered : Action::kAge));
  assert(!plan.deadline_ms && driver->NextDeadline() == timer);

  append.previous = usage.tip;
  ++append.leader_commit;
  assert(!driver->ReceiveAppend(10, append, {&fee, 1}, reply) && reply.success);
  assert(!driver->GetLogUsage(usage) && usage.changes.value().oldest_ms == oldest);
  assert(usage.changes->latest_index == append.leader_commit);

  const auto fail = [](const auto&) {
    return SnapshotPublication{.error = std::make_error_code(std::errc::no_space_on_device)};
  };
  assert(driver->SaveSnapshot(11, fail) == std::errc::no_space_on_device);
  assert(!driver->GetLogUsage(usage) && usage.changes.value().oldest_ms == oldest);
  assert(!driver->SaveSnapshot(12, [](const auto&) { return SnapshotPublication{.error = {}, .published = true}; }));
  assert(!driver->GetLogUsage(usage) && !usage.changes);
  assert(!driver->PlanSnapshot(12, policy, SnapshotCheck::kPressure, plan));
  assert(!plan.Due() && plan.action == Action::kUnchanged);

  // A configuration changes the next image even when the host has no
  // command to apply. A later no-op must leave the original time alone.
  const auto voters = Config().initial_voters.peers;
  const LogEntryView config{.term = 2, .kind = EntryKind::kConfiguration, .voters = voters};
  append.previous = usage.tip;
  ++append.leader_commit;
  assert(!driver->ReceiveAppend(14, append, {&config, 1}, reply) && reply.success);
  assert(!driver->GetLogUsage(usage) && usage.changes.value().oldest_ms == 14);
  const LogEntryView noop{.term = 2, .kind = EntryKind::kNoOp};
  append.previous = usage.tip;
  ++append.leader_commit;
  assert(!driver->ReceiveAppend(27, append, {&noop, 1}, reply) && reply.success);
  assert(!driver->GetLogUsage(usage) && usage.changes.value().oldest_ms == 14);
  assert(usage.changes->latest_index + 1 == usage.applied && usage.since_snapshot.entries == 2);
  assert(!driver->PlanSnapshot(27, policy, SnapshotCheck::kRoutine, plan));
  assert(plan.action == Action::kAge && plan.Due());
  assert(driver->PlanSnapshot(26, policy, SnapshotCheck::kRoutine, plan) == std::errc::invalid_argument);
  assert(plan.action == Action::kAge && plan.Due());
}

// A disk worker can still be saving Dave when the application changes
// the name to Steve. Only the earlier prefix belongs in the snapshot.
void PublishFrozenPrefix() {
  Disk disk;
  std::error_code error;
  auto driver = Driver::Open(
      Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, error);
  assert(driver && !error);

  SnapshotCut first, second;
  assert(driver->PrepareSnapshot(0, first) == std::errc::invalid_argument);
  assert(!driver->Tick(40));
  LogPosition position;
  assert(!driver->Submit(41, 1, "Dave", position));
  assert(!driver->PrepareSnapshot(42, first));
  assert(first.Metadata().position.index == 2 && first.Metadata().position.term == 1);
  assert(first.Metadata().voters.peers == Config({"a"}).initial_voters.peers);

  assert(!driver->Submit(43, 1, "Steve", position));
  assert(!driver->PrepareSnapshot(44, second));
  assert(second.Metadata().position.index == 3 && driver->AppliedIndex() == 3);
  LogUsage usage;
  assert(!driver->GetLogUsage(usage) && usage.changes.value().oldest_ms == 41);

  std::vector<uint64_t> published;
  const auto publish = [&](const SnapshotMetadata& metadata) {
    published.push_back(metadata.position.index);
    return SnapshotPublication{.error = {}, .published = true};
  };
  assert(driver->PublishSnapshot(45, {}, publish) == std::errc::invalid_argument);
  assert(!driver->PublishSnapshot(45, first, publish));
  assert(driver->AppliedIndex() == 3 && disk.first == 3 && disk.log.size() == 1 && disk.log[0].data == "Steve");
  assert(driver->PublishSnapshot(46, first, publish) == std::errc::invalid_argument);

  // Dave's timestamp no longer describes the suffix above this cut.
  assert(!driver->GetLogUsage(usage) && usage.changes.value().latest_index == 3 && !usage.changes->oldest_ms);

  // The host can abandon a stage before rename. An error syncing the
  // rename leaves recovery to decide which snapshot is on disk.
  const auto io = std::make_error_code(std::errc::io_error);
  for (bool renamed : {false, true}) {
    const auto fail = [&](const auto&) { return SnapshotPublication{.error = io, .published = renamed}; };
    assert(driver->PublishSnapshot(47, second, fail) == io);
    ReplicaView view;
    assert(driver->GetView(view) == (renamed ? io : std::error_code{}));
    assert(disk.first == 3 && disk.log.size() == 1);
  }

  assert(published == std::vector<uint64_t>{2});
}

// A publisher can lose its result before reporting whether it renamed
// the image. Even a request queued before the failure must stay local.
void LostPublication(bool frozen, bool switched) {
  Disk disk;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, LogEntry) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));
  LogPosition fee;
  assert(!driver->Submit(41, 1, "7", fee));
  SnapshotCut cut;
  if (frozen) assert(!driver->PrepareSnapshot(42, cut));

  MembershipRead read;
  MembershipView current;
  assert(!driver->BeginMembershipRead(43, 1, read) && !driver->CheckMembershipRead(read, current));
  assert(!driver->ChangeVoters(43, current, {"a", "b"}));
  std::optional<SnapshotMetadata> saved;
  struct Lost {};
  const auto publish = [&](const SnapshotMetadata& image) -> SnapshotPublication {
    assert(image.position.index == fee.index);
    if (switched) saved = image;
    throw Lost{};
  };
  try {
    if (frozen) {
      (void)driver->PublishSnapshot(44, cut, publish);
    } else {
      (void)driver->SaveSnapshot(44, publish);
    }
    assert(false);
  } catch (const Lost&) {
  }

  assert(saved.has_value() == switched && disk.first == 1 && disk.log.size() == 2);
  assert(driver->TakeRequests().empty());
  ReplicaView view;
  assert(driver->GetView(view) == std::errc::io_error);
  assert(driver->Tick(50) == std::errc::io_error);
}

void IgnoreOldSnapshotWriter() {
  Disk disk;
  const auto open = [&] {
    std::error_code error;
    auto driver = Driver::Open(
        Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
        [](uint64_t, const LogEntry&) { return std::error_code{}; }, error);
    assert(driver && !error);
    return driver;
  };

  // The same heartbeat commits index one after each open. Metadata
  // alone cannot tell which application instance froze the image.
  disk.term_vote.term = 3;
  disk.log = {{.term = 3, .kind = EntryKind::kData, .data = "Dave", .voters = {}}};
  const auto prepare = [](Driver& driver) {
    const protocol::AppendHeader heartbeat{.route = {.group = "g", .from = "b", .to = "a"},
                                           .term = 3,
                                           .previous = {.term = 3, .index = 1},
                                           .leader_commit = 1};
    protocol::AppendResponse reply;
    assert(!driver.ReceiveAppend(1, heartbeat, {}, reply) && reply.success);
    SnapshotCut cut;
    assert(!driver.PrepareSnapshot(2, cut));
    return cut;
  };

  auto driver = open();
  const auto old = prepare(*driver);
  driver.reset();
  driver = open();
  const auto current = prepare(*driver);
  unsigned calls = 0;
  const auto publish = [&](const auto&) {
    ++calls;
    return SnapshotPublication{.error = {}, .published = true};
  };
  assert(driver->PublishSnapshot(3, old, publish) == std::errc::invalid_argument);
  assert(calls == 0 && disk.first == 1);
  assert(!driver->PublishSnapshot(4, current, publish));
  assert(calls == 1 && disk.first == 2);
}

void CaptureUpdatesSnapshotPosition() {
  Disk disk;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  ReplicaView view;
  assert(!driver->GetView(view) && view.snapshot.index == 0 && view.snapshot.term == 0 && view.applied == 1);
  assert(view.configuration_index == 0);
  LogUsage usage;
  assert(!driver->GetLogUsage(usage) && !usage.changes && usage.since_snapshot.entries == 1);
  const LogPosition position{.term = view.term, .index = view.applied};

  ReadQuorum before;
  assert(!driver->BeginReadQuorum(40, position.term, before) && !driver->CheckReadQuorum(before));
  assert(!driver->SaveSnapshot(41, [&](const SnapshotMetadata& metadata) {
    assert(metadata.position.index == position.index && metadata.position.term == position.term);
    return SnapshotPublication{.error = {}, .published = true};
  }));

  assert(!driver->GetView(view) && view.snapshot.index == position.index && view.snapshot.term == position.term);
  assert(disk.first == position.index + 1 && disk.log.empty());
  assert(view.configuration_index == position.index && view.term == position.term);
  assert(driver->CheckReadQuorum(before) == std::errc::operation_not_permitted);

  ReadQuorum after;
  assert(!driver->BeginReadQuorum(42, position.term, after) && !driver->CheckReadQuorum(after));
}

}  // namespace
}  // namespace quorumkit::raft::test

int main() {
  quorumkit::raft::test::LastSnapshotCut();
  quorumkit::raft::test::RejectUnreadableSnapshotBoundary();
  quorumkit::raft::test::InterruptedInstall(false);
  quorumkit::raft::test::InterruptedInstall(true);
  quorumkit::raft::test::RetryAfterFollowerCompaction();
  quorumkit::raft::test::RestoreBeforeTraffic();
  quorumkit::raft::test::RotateOffers();
  quorumkit::raft::test::CheckQuorumAfterSlowSnapshot(0, true);
  quorumkit::raft::test::CheckQuorumAfterSlowSnapshot(0, false);
  quorumkit::raft::test::CheckQuorumAfterSlowSnapshot(55, true);
  quorumkit::raft::test::CheckQuorumAfterSlowSnapshot(55, false);
  quorumkit::raft::test::IgnoreSnapshotDownloadFromClosedDriver();
  quorumkit::raft::test::ReopenAfterSecondSnapshotLoadFailure();
  quorumkit::raft::test::OldestChange(false);
  quorumkit::raft::test::OldestChange(true);
  quorumkit::raft::test::PublishFrozenPrefix();
  for (bool frozen : {false, true}) {
    quorumkit::raft::test::LostPublication(frozen, false);
    quorumkit::raft::test::LostPublication(frozen, true);
  }
  quorumkit::raft::test::IgnoreOldSnapshotWriter();
  quorumkit::raft::test::CaptureUpdatesSnapshotPosition();
}
