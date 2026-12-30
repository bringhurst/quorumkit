#include "driver_fixture.hpp"

namespace quorumkit::raft::test {
namespace {

enum class ConflictReply { kHint, kNoHint, kOutOfRange };

void BacktrackAppend(ConflictReply mode, bool leader_has_conflict_term) {
  constexpr uint64_t kTip = 32;
  const uint64_t shared = leader_has_conflict_term ? 4 : 1;
  Disk local;
  Disk remote;
  local.term_vote.term = remote.term_vote.term = 4;
  for (uint64_t index = 1; index <= kTip; ++index) {
    const uint64_t follower_term = index == 1 ? 1 : 3;
    local.log.push_back(
        {.term = index <= shared ? follower_term : 4, .kind = EntryKind::kNoOp, .data = {}, .voters = {}});
    remote.log.push_back({.term = follower_term, .kind = EntryKind::kNoOp, .data = {}, .voters = {}});
  }

  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };
  std::error_code ec;
  auto leader = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(local), {}, 0, apply, ec);
  assert(leader && !ec);
  auto config = Config();
  config.local_peer = "b";
  auto follower = Driver::Open(config, kTiming, std::make_unique<MemoryStorage>(remote), {}, 0, apply, ec);
  assert(follower && !ec);

  const auto take = [&](RequestKind kind) {
    auto requests = leader->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.peer == "b" && requests.front().token.kind == kind);
    return std::move(requests.front());
  };
  assert(!leader->Tick(40));
  for (const bool pre_vote : {true, false}) {
    const auto request = take(pre_vote ? RequestKind::kPreVote : RequestKind::kVote);
    protocol::VoteResponse granted;
    assert(!follower->ReceiveVote(40, std::get<protocol::VoteRequest>(request.request), pre_vote, granted));
    assert(granted.granted);
    const Reply reply = granted;
    assert(!leader->Complete(40, request.token, &reply));
  }

  const auto receive = [&](TimeMs now, const protocol::AppendRequest& request) {
    std::vector<LogEntryView> entries;
    for (const auto& entry : request.entries) {
      entries.push_back({.term = entry.term,
                         .kind = entry.kind,
                         .data = entry.data,
                         .voters = entry.voters.peers,
                         .old_voters = entry.voters.old_peers});
    }

    protocol::AppendResponse reply;
    assert(!follower->ReceiveAppend(now, request.header, entries, reply));
    return reply;
  };

  const auto first = take(RequestKind::kAppend);
  const auto& probe = std::get<protocol::AppendRequest>(first.request);
  assert(probe.header.previous.index == kTip);
  auto mismatch = receive(40, probe);
  assert(!mismatch.success && mismatch.last_index == kTip && mismatch.conflict_start);
  assert(mismatch.conflict_start->index == 2 && mismatch.conflict_start->term == 3);
  if (mode == ConflictReply::kNoHint) {
    mismatch.conflict_start.reset();
  } else if (mode == ConflictReply::kOutOfRange) {
    mismatch.conflict_start->index = kTip + 1;
  }

  const Reply rejected = mismatch;
  assert(!leader->Complete(40, first.token, &rejected));
  ReplicaView before;
  assert(!leader->GetView(before) && before.committed == 0 && !before.leader_ready);
  assert(before.replication.front().next_index == (mode == ConflictReply::kHint ? shared + 1 : kTip));

  assert(!leader->Tick(50));
  const auto second = take(RequestKind::kAppend);
  const auto& retry = std::get<protocol::AppendRequest>(second.request);
  assert(!leader->Complete(50, first.token, &rejected));
  assert(retry.header.previous.index == (mode == ConflictReply::kHint ? shared : kTip - 1));
  if (mode != ConflictReply::kHint) {
    assert(!receive(50, retry).success);
    return;
  }

  const auto accepted = receive(50, retry);
  assert(accepted.success && !accepted.conflict_start && accepted.last_index == kTip + 1);
  const Reply replicated = accepted;
  assert(!leader->Complete(50, second.token, &replicated));
  ReplicaView after;
  assert(!leader->GetView(after) && after.committed == kTip + 1 && after.leader_ready);

  // Even a rejection for the current request cannot move behind a match.
  assert(!leader->Tick(60));
  const auto heartbeat = take(RequestKind::kAppend);
  const Reply old_hint = protocol::AppendResponse{
      .term = 5, .success = false, .last_index = kTip + 1, .conflict_start = LogPosition{.term = 3, .index = 2}};
  assert(!leader->Complete(60, heartbeat.token, &old_hint));
  assert(!leader->GetView(after) && after.committed == kTip + 1 && after.replication.front().next_index == kTip + 2);
}

void IgnoreAppendReplyFromClosedDriver() {
  Disk disk;
  const auto open = [&](TimeMs now) {
    std::error_code ec;
    auto driver = Driver::Open(
        Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, now,
        [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
    assert(driver && !ec);
    return driver;
  };
  const auto campaign = [](Driver& driver, TimeMs now, uint64_t term) {
    const auto take = [&](RequestKind kind) {
      auto requests = driver.TakeRequests();
      assert(requests.size() == 1 && requests.front().token.kind == kind);
      return std::move(requests.front().token);
    };
    assert(!driver.Tick(now));
    const Reply pre_vote = protocol::VoteResponse{.term = term - 1, .granted = true, .previous_term = {}};
    assert(!driver.Complete(now, take(RequestKind::kPreVote), &pre_vote));
    const Reply vote = protocol::VoteResponse{.term = term, .granted = true, .previous_term = {}};
    assert(!driver.Complete(now, take(RequestKind::kVote), &vote));
    return take(RequestKind::kAppend);
  };

  auto driver = open(0);
  const auto old = campaign(*driver, 40, 1);
  driver.reset();
  driver = open(50);
  const auto current = campaign(*driver, 90, 2);
  assert(old.id == current.id);

  // A reply to the closed leader's request reports the follower's new term.
  const Reply stale = protocol::AppendResponse{.term = 2, .success = false, .last_index = 0};
  assert(!driver->Complete(91, old, &stale));

  const Reply accepted = protocol::AppendResponse{.term = 2, .success = true, .last_index = 2};
  assert(!driver->Complete(91, current, &accepted));
  ReplicaView view;
  assert(!driver->GetView(view) && view.leader_ready && view.committed == 2);
}

void ReportReplicationErrors() {
  Disk disk;
  disk.term_vote.term = 2;
  disk.first = 5;
  auto timing = kTiming;
  timing.send_snapshots = true;
  const Startup startup{.find_snapshot =
                            [](std::optional<SnapshotMetadata>& snapshot) {
                              snapshot = SnapshotMetadata{.position = {.term = 2, .index = 4},
                                                          .voters = Config().initial_voters};
                              return std::error_code{};
                            },
                        .prepare = {},
                        .load_snapshot = [](const SnapshotMetadata&) { return std::error_code{}; }};
  std::error_code ec;
  auto driver = Driver::Open(
      Config(), timing, std::make_unique<MemoryStorage>(disk), startup, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  const auto token = [&](RequestKind kind) {
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.peer == "b" && requests.front().token.kind == kind);
    return requests.front().token;
  };
  const auto progress_is = [&](int errors, std::optional<TimeMs> sent) {
    ReplicaView view;
    assert(!driver->GetView(view) && view.replication.size() == 1);
    const auto& peer = view.replication.front();
    return peer.consecutive_errors == errors && peer.last_append_send_ms == sent;
  };

  const Reply pre_vote = protocol::VoteResponse{.term = 2, .granted = true, .previous_term = {}};
  const Reply vote = protocol::VoteResponse{.term = 3, .granted = true, .previous_term = {}};
  assert(!driver->Complete(40, token(RequestKind::kPreVote), &pre_vote));
  assert(!driver->Complete(40, token(RequestKind::kVote), &vote) && progress_is(0, {}));

  const auto lost = token(RequestKind::kAppend);
  assert(!driver->Complete(40, lost, nullptr) && progress_is(1, {}));
  assert(!driver->Tick(50));

  const Reply mismatch = protocol::AppendResponse{.term = 3, .success = false, .last_index = 0};
  assert(!driver->Complete(50, lost, &mismatch, 900) && progress_is(1, {}));
  assert(driver->Complete(50, token(RequestKind::kAppend), &vote) == std::errc::bad_message && progress_is(2, {}));

  const Reply old_term = protocol::AppendResponse{.term = 2, .success = false, .last_index = 0};
  assert(!driver->Tick(60));
  assert(!driver->Complete(60, token(RequestKind::kAppend), &old_term, 910) && progress_is(0, {}));

  assert(!driver->Tick(70));
  assert(!driver->Complete(71, token(RequestKind::kAppend), &mismatch, 920) && progress_is(0, 920));
  assert(!driver->Tick(80));
  assert(!driver->Complete(80, token(RequestKind::kSnapshot), nullptr) && progress_is(1, 920));

  const Reply installed = protocol::SnapshotResponse{.term = 3, .success = true};
  assert(!driver->Tick(90));
  assert(!driver->Complete(90, token(RequestKind::kSnapshot), &installed, 940) && progress_is(1, 920));

  const Reply appended = protocol::AppendResponse{.term = 3, .success = true, .last_index = 5};
  assert(!driver->Tick(100));
  const auto append = token(RequestKind::kAppend);
  assert(!driver->Complete(101, append, &appended, 950) && progress_is(0, 950));
}

void CountOnlyTheSentAppendPrefix() {
  Disk disk;
  std::vector<std::string> applied;
  std::error_code ec;
  auto driver = Driver::Open(
      Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [&](uint64_t, const LogEntry& entry) {
        if (entry.kind == EntryKind::kData) {
          applied.push_back(entry.data);
        }
        return std::error_code{};
      },
      ec);
  assert(driver && !ec && !driver->Tick(40));

  const auto take = [&](RequestKind kind) {
    auto requests = driver->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.kind == kind);
    return std::move(requests.front());
  };
  const Reply pre_vote = protocol::VoteResponse{.term = 0, .granted = true, .previous_term = {}};
  const Reply vote = protocol::VoteResponse{.term = 1, .granted = true, .previous_term = {}};
  assert(!driver->Complete(40, take(RequestKind::kPreVote).token, &pre_vote));
  assert(!driver->Complete(40, take(RequestKind::kVote).token, &vote));

  // The follower reports a longer tip. Only the sent prefix can count.
  const Reply success = protocol::AppendResponse{.term = 1, .success = true, .last_index = 100};
  assert(!driver->Complete(40, take(RequestKind::kAppend).token, &success));
  LogPosition first, second;
  assert(!driver->Submit(41, 1, "first", first));
  const auto sent = take(RequestKind::kAppend);
  assert(!driver->Submit(42, 1, "second", second) && driver->TakeRequests().empty());
  assert(!driver->Complete(43, sent.token, &success));
  assert(driver->AppliedIndex() == first.index && applied == std::vector<std::string>{"first"});

  assert(!driver->Tick(52));
  const auto later = take(RequestKind::kAppend);
  const auto& append = std::get<protocol::AppendRequest>(later.request);
  assert(append.header.previous.index == first.index && append.header.previous.term == first.term);
  assert(append.entries.size() == 1 && append.entries.front().data == "second");

  const Reply rejected = protocol::AppendResponse{.term = 1, .success = false, .last_index = 0};
  assert(!driver->Complete(52, sent.token, &rejected));
  assert(!driver->Complete(52, sent.token, &success));
  assert(driver->AppliedIndex() == first.index);

  assert(!driver->Complete(53, later.token, &success));
  assert(driver->AppliedIndex() == second.index && (applied == std::vector<std::string>{"first", "second"}));
}

void ReadOnlyFollowers(bool pause_first) {
  // Try both packet orders. A read-only voter must never borrow the
  // other voter's longer batch or shorten that voter's request.
  const auto paused_peer = pause_first ? "b" : "c";
  Disk disk;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a", "b", "c"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  const auto grant = [&](RequestKind kind, uint64_t term) {
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 2);
    const auto& token = requests.front().token;
    assert(token.peer == "b" && token.kind == kind);
    const Reply reply = protocol::VoteResponse{.term = term, .granted = true, .previous_term = {}};
    assert(!driver->Complete(40, token, &reply));
  };
  grant(RequestKind::kPreVote, 0);
  grant(RequestKind::kVote, 1);

  const auto ack = [&](TimeMs now, const OutboundRequest& sent, std::optional<bool> read_only) {
    const auto& request = std::get<protocol::AppendRequest>(sent.request);
    const Reply reply = protocol::AppendResponse{.term = 1,
                                                 .success = true,
                                                 .last_index = request.header.previous.index + request.entries.size(),
                                                 .read_only = read_only};
    assert(!driver->Complete(now, sent.token, &reply));
  };
  for (const auto& sent : driver->TakeRequests()) {
    ack(40, sent, {});
  }

  assert(!driver->Tick(50));
  const auto heartbeats = driver->TakeRequests();
  assert(heartbeats.size() == 2);
  LogPosition position;
  assert(!driver->Submit(51, 1, "before", position) && driver->TakeRequests().empty());
  for (const auto& sent : heartbeats) {
    ack(52, sent, sent.token.peer == paused_peer);
  }

  assert(!driver->Tick(61));
  const auto prefix = driver->TakeRequests();
  assert(prefix.size() == 2);
  for (const auto& sent : prefix) {
    const auto& entries = std::get<protocol::AppendRequest>(sent.request).entries;
    assert(entries.size() == 1 && entries.front().data == "before");
    ack(61, sent, false);
  }

  assert(!driver->Submit(62, 1, "later", position));
  ReplicaView view;
  assert(!driver->GetView(view) && view.replication.size() == 2);
  const auto& paused = view.replication[pause_first ? 0 : 1];
  const auto& active = view.replication[pause_first ? 1 : 0];
  assert(paused.peer == paused_peer && paused.next_index == position.index && paused.read_only_from == position.index);
  assert(paused.append_entries == 0 && !paused.installing_snapshot);
  assert(active.peer != paused_peer && active.next_index == position.index && !active.read_only_from);
  assert(active.append_entries == 1 && !active.installing_snapshot);

  const auto suffix = driver->TakeRequests();
  assert(suffix.size() == 2);
  for (const auto& sent : suffix) {
    const auto& entries = std::get<protocol::AppendRequest>(sent.request).entries;
    assert(entries.size() == (sent.token.peer == paused_peer ? 0 : 1));
    ack(62, sent, {});
  }

  assert(!driver->Tick(72));
  for (const auto& sent : driver->TakeRequests()) {
    ack(72, sent, true);
  }
  assert(!driver->GetView(view) && view.read_only && view.leader_ready);
  assert(driver->Submit(73, 1, "blocked", position) == std::errc::read_only_file_system);
  assert(disk.log.size() == 3);

  assert(!driver->Tick(82));
  for (const auto& sent : driver->TakeRequests()) {
    ack(82, sent, false);
  }
  assert(!driver->GetView(view) && !view.read_only);
  assert(!driver->Submit(83, 1, "resumed", position));
  const auto resumed = driver->TakeRequests();
  assert(resumed.size() == 2);
  const auto& caught_up = resumed[pause_first ? 0 : 1];
  const auto& restored = std::get<protocol::AppendRequest>(caught_up.request).entries;
  assert(caught_up.token.peer == paused_peer && restored.size() == 2);
  assert(restored[0].data == "later" && restored[1].data == "resumed");
  for (const auto& sent : resumed) {
    ack(83, sent, false);
  }

  assert(!driver->ChangeVoters(84, InitialVoters({"a", "b", "c"}), {"a", "b", "c", "d"}));
  assert(!driver->GetView(view) && view.replication.size() == 3);
  assert(view.replication.back().peer == "d" && view.voters.peers.size() == 3);
  assert(!driver->CancelVoterCatchup(85, 1));
  assert(!driver->GetView(view) && view.replication.size() == 2);
}

void CompleteOverlappingAppends(std::size_t flights, std::size_t pending_entries) {
  Disk leader_disk;
  Disk follower_disk;
  auto timing = kTiming;
  timing.max_entries_per_append = 1;
  timing.max_append_flights = flights;
  timing.max_pending_append_entries = pending_entries;

  std::vector<std::string> applied;
  const auto apply = [&](uint64_t, const LogEntry& entry) {
    if (entry.kind == EntryKind::kData) {
      applied.push_back(entry.data);
    }
    return std::error_code{};
  };
  auto follower_config = Config();
  follower_config.local_peer = "b";
  std::error_code ec;
  auto leader = Driver::Open(Config(), timing, std::make_unique<MemoryStorage>(leader_disk), {}, 0, apply, ec);
  const auto open_follower = [&](TimeMs now) {
    return Driver::Open(
        follower_config, timing, std::make_unique<MemoryStorage>(follower_disk), {}, now,
        [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  };
  auto follower = open_follower(0);
  assert(leader && follower && !ec);
  ElectWithFollower(*leader, *follower, 40);
  ReplicateToFollower(*leader, *follower, 40, 40);

  const auto take = [&](uint64_t previous, std::string_view data) {
    auto requests = leader->TakeRequests();
    assert(requests.size() == 1);
    auto request = std::move(requests.front());
    const auto& append = std::get<protocol::AppendRequest>(request.request);
    assert(append.header.previous.index == previous && append.entries.size() == 1 && append.entries[0].data == data);
    return request;
  };
  const auto deliver = [&](TimeMs now, const OutboundRequest& request, bool success) -> Reply {
    const auto& append = std::get<protocol::AppendRequest>(request.request);
    const LogEntryView view{.term = append.entries[0].term, .kind = EntryKind::kData, .data = append.entries[0].data};
    protocol::AppendResponse response;
    assert(!follower->ReceiveAppend(now, append.header, {&view, 1}, response) && response.success == success);
    return response;
  };

  LogPosition one, two, three, four;
  assert(!leader->Submit(41, 1, "one", one));
  const auto first = take(1, "one");
  ReadQuorum read;
  assert(!leader->BeginReadQuorum(41, 1, read) && leader->TakeRequests().empty());
  assert(!leader->Submit(42, 1, "two", two));
  const auto second = take(one.index, "two");
  assert(!leader->Submit(43, 1, "three", three));
  const auto third = take(two.index, "three");
  assert(!leader->Submit(44, 1, "four", four) && leader->TakeRequests().empty());
  assert(leader->AppliedIndex() == 1 && leader->CheckReadQuorum(read) == std::errc::resource_unavailable_try_again);

  // Hold a rejection for the second append. Retry delivery of that packet
  // after its predecessor arrives. Count the third reply first.
  const auto late_rejection = deliver(44, second, false);
  const auto late_success = deliver(45, first, true);
  (void)deliver(46, second, true);
  const auto success = deliver(47, third, true);
  assert(!leader->Complete(47, third.token, &success));
  assert(leader->AppliedIndex() == three.index && !leader->CheckReadQuorum(read));
  assert(!leader->Complete(48, second.token, &late_rejection));
  assert(!leader->Complete(49, first.token, &late_success));
  assert(!leader->Complete(50, third.token, &success));
  assert(leader->AppliedIndex() == three.index && !leader->CheckReadQuorum(read));
  assert((applied == std::vector<std::string>{"one", "two", "three"}));

  assert(!leader->Tick(54));
  const auto fourth = take(three.index, "four");
  const Reply old_term = protocol::AppendResponse{.term = 0, .success = true, .last_index = four.index};
  assert(!leader->Complete(55, fourth.token, &old_term) && leader->AppliedIndex() == three.index);
  assert(!leader->Tick(64));
  const auto retry = take(three.index, "four");
  const auto last = deliver(65, retry, true);
  assert(!leader->Complete(65, retry.token, &last));
  assert(leader->AppliedIndex() == four.index && applied.back() == "four");

  // Losing an earlier append leaves a gap for later packets. Probe from
  // the last durable match once the outstanding appends have completed.
  LogPosition five, six, seven;
  assert(!leader->Submit(66, 1, "five", five));
  const auto lost = take(four.index, "five");
  assert(!leader->Submit(67, 1, "six", six));
  const auto missing_prefix = take(five.index, "six");
  const auto rejected = deliver(68, missing_prefix, false);
  assert(!leader->Complete(68, missing_prefix.token, &rejected));
  assert(!leader->Submit(69, 1, "seven", seven) && leader->TakeRequests().empty());
  assert(!leader->Complete(70, lost.token, nullptr));
  assert(leader->AppliedIndex() == four.index);

  follower.reset();
  follower = open_follower(71);
  assert(follower && !ec);
  assert(!leader->Tick(79));
  const auto probe = take(four.index, "five");
  assert(!leader->Tick(89) && leader->TakeRequests().empty());
  const auto repaired = deliver(90, probe, true);
  assert(!leader->Complete(90, probe.token, &repaired));
  assert(leader->AppliedIndex() == five.index && applied.back() == "five");

  assert(!leader->Tick(99));
  const auto next = take(five.index, "six");
  const auto appended = deliver(100, next, true);
  assert(!leader->Complete(100, missing_prefix.token, &rejected));
  assert(leader->AppliedIndex() == five.index);
  assert(!leader->Complete(100, next.token, &appended));
  assert(leader->AppliedIndex() == six.index && applied.back() == "six");
}

void DifferentFlightBudgets() {
  // B and C need the same next index. Only B has acknowledged both
  // earlier entries. C has room for just one more in its window.
  Disk disk;
  auto timing = kTiming;
  timing.max_append_flights = 2;
  timing.max_pending_append_entries = 3;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a", "b", "c"}), timing, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  const auto take = [&] {
    auto packets = driver->TakeRequests();
    assert(packets.size() == 2 && packets[0].token.peer == "b" && packets[1].token.peer == "c");
    return packets;
  };
  const Reply pre_vote = protocol::VoteResponse{.term = 0, .granted = true, .previous_term = {}};
  const Reply vote = protocol::VoteResponse{.term = 1, .granted = true, .previous_term = {}};
  assert(!driver->Complete(40, take()[0].token, &pre_vote));
  assert(!driver->Complete(40, take()[0].token, &vote));
  const Reply success = protocol::AppendResponse{.term = 1, .success = true, .last_index = {}};
  for (const auto& packet : take()) {
    assert(!driver->Complete(40, packet.token, &success));
  }

  using Proposal = Driver::Proposal;
  LogPosition last;
  const Proposal names[] = {{1, "Dave"}, {1, "Steve"}};
  assert(!driver->SubmitBatch(41, names, last));
  const auto first = take();
  const auto& north = std::get<protocol::AppendRequest>(first[0].request);
  const auto& south = std::get<protocol::AppendRequest>(first[1].request);
  assert(north.header.route.to == "b" && south.header.route.to == "c");
  assert(first[0].token.id != first[1].token.id);
  assert(north.entries.size() == 2 && south.entries.size() == 2);
  assert(&north.entries.front() == &south.entries.front());
  assert(!driver->Complete(41, first[0].token, &success));

  const Proposal updates[] = {{1, "checked"}, {1, "filed"}, {1, "confirmed"}};
  assert(!driver->SubmitBatch(42, updates, last));
  const auto second = take();
  const auto& full = std::get<protocol::AppendRequest>(second[0].request);
  const auto& short_request = std::get<protocol::AppendRequest>(second[1].request);
  assert(full.header.previous.index == 3 && full.entries.size() == 3);
  assert(short_request.header.previous.index == 3 && short_request.entries.size() == 1);
  assert(short_request.entries.front().data == "checked");

  // C confirms only the first update. A late rejection of the original
  // packet must leave that match in place. Retry the rest after B times out.
  assert(!driver->Complete(43, second[1].token, &success) && driver->AppliedIndex() == 4);
  const Reply late = protocol::AppendResponse{.term = 1, .success = false, .last_index = 1};
  assert(!driver->Complete(44, first[1].token, &late));
  assert(!driver->Complete(45, second[0].token, nullptr));
  assert(!driver->Tick(52));
  const auto retry = take();
  const auto& remaining = std::get<protocol::AppendRequest>(retry[1].request);
  assert(remaining.header.previous.index == 4 && remaining.entries.size() == 2);
  assert(remaining.entries[0].data == "filed" && remaining.entries[1].data == "confirmed");
  assert(!driver->Complete(53, retry[1].token, &success) && driver->AppliedIndex() == last.index);
}

void DrainAppendsBeforeSnapshotFallback() {
  Disk disk;
  auto timing = kTiming;
  timing.max_entries_per_append = 1;
  timing.max_append_flights = 2;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a", "b", "c"}), timing, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  const auto take_both = [&](RequestKind kind) {
    auto requests = driver->TakeRequests();
    assert(requests.size() == 2 && requests[0].token.peer == "b" && requests[1].token.peer == "c");
    assert(requests[0].token.kind == kind && requests[1].token.kind == kind);
    return requests;
  };
  const Reply pre_vote = protocol::VoteResponse{.term = 0, .granted = true, .previous_term = {}};
  const Reply vote = protocol::VoteResponse{.term = 1, .granted = true, .previous_term = {}};
  assert(!driver->Complete(40, take_both(RequestKind::kPreVote)[0].token, &pre_vote));
  assert(!driver->Complete(40, take_both(RequestKind::kVote)[0].token, &vote));
  const Reply success = protocol::AppendResponse{.term = 1, .success = true, .last_index = {}};
  for (const auto& request : take_both(RequestKind::kAppend)) {
    assert(!driver->Complete(40, request.token, &success));
  }

  LogPosition position;
  assert(!driver->Submit(41, 1, "one", position));
  auto first = take_both(RequestKind::kAppend);
  assert(!driver->Complete(41, first[0].token, &success));

  // B has finished sending. Drop its reference before the snapshot
  // removes the log entry. C's packet must still own the command.
  std::get<protocol::AppendRequest>(first[0].request).entries = {};
  assert(!driver->Submit(42, 1, "two", position));
  const auto second = take_both(RequestKind::kAppend);
  assert(!driver->Complete(42, second[0].token, &success));
  assert(driver->AppliedIndex() == position.index);
  assert(!driver->SaveSnapshot(43, [&](const SnapshotMetadata& metadata) {
    assert(metadata.position.index == position.index);
    return SnapshotPublication{.error = {}, .published = true};
  }));

  const auto heartbeat = [&](TimeMs now) {
    assert(!driver->Tick(now));
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 1 && requests[0].token.peer == "b" && requests[0].token.kind == RequestKind::kAppend);
    assert(!driver->Complete(now, requests[0].token, &success));
  };
  heartbeat(52);
  assert(!driver->Complete(53, second[1].token, nullptr));
  heartbeat(62);
  assert(!driver->Complete(63, first[1].token, nullptr));

  assert(!driver->Tick(72));
  const auto requests = driver->TakeRequests();
  assert(requests.size() == 2 && requests[1].token.peer == "c" && requests[1].token.kind == RequestKind::kSnapshot);
  assert(std::get<protocol::SnapshotRequest>(requests[1].request).snapshot.position.index == position.index);
  assert(!driver->Complete(72, requests[0].token, &success));
  assert(!driver->Complete(72, first[1].token, &success));
  assert(!driver->Complete(72, second[1].token, &success));
  const Reply installed = protocol::SnapshotResponse{.term = 1, .success = true};
  assert(!driver->Complete(73, requests[1].token, &installed));
  assert(!driver->Submit(74, 1, "after snapshot", position));
  const auto after = take_both(RequestKind::kAppend);
  assert(std::get<protocol::AppendRequest>(after[1].request).header.previous.index + 1 == position.index);

  driver.reset();
  assert(disk.first == 4 && std::get<protocol::AppendRequest>(first[1].request).entries.front().data == "one");
}

void BatchDataToTarget() {
  Disk disk;
  auto options = kTiming;
  options.max_bytes_per_append = 10;
  options.append_bytes_target = 4;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), options, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec && !driver->Tick(40));

  LogPosition position;
  for (const auto payload : {"abc", "def", "large", "tail"}) {
    assert(!driver->Submit(41, 1, payload, position));
  }

  assert(!driver->ChangeVoters(42, InitialVoters({"a"}), {"a", "b"}));
  const auto reply = [&](TimeMs now, bool matched, std::vector<std::string> expected) {
    const auto sent = driver->TakeRequests();
    assert(sent.size() == 1 && sent.front().token.kind == RequestKind::kAppend);
    const auto& batch = std::get<protocol::AppendRequest>(sent.front().request);
    std::vector<std::string> data;
    for (const auto& entry : batch.entries) {
      if (entry.kind == EntryKind::kData) {
        data.push_back(entry.data);
      }
    }

    assert(data == expected);
    const Reply response = protocol::AppendResponse{.term = 1, .success = matched, .last_index = {0}};
    assert(!driver->Complete(now, sent.front().token, &response));
  };

  reply(42, false, {});
  assert(!driver->Tick(52));
  reply(52, true, {"abc", "def"});
  assert(!driver->Tick(62));
  reply(62, true, {"large"});
  assert(!driver->Tick(72));
  reply(72, true, {"tail"});
}

void RejectOversizedProposal() {
  Disk disk;
  auto options = kTiming;
  options.max_bytes_per_append = 4;
  std::error_code ec;
  std::vector<std::string> applied;
  auto driver = Driver::Open(
      Config({"a"}), options, std::make_unique<MemoryStorage>(disk), {}, 0,
      [&](uint64_t, const LogEntry& entry) {
        if (entry.kind == EntryKind::kData) {
          applied.push_back(entry.data);
        }

        return std::error_code{};
      },
      ec);
  assert(driver && !ec && !driver->Tick(40));

  ReplicaView view;
  assert(!driver->GetView(view) && view.leader_ready && view.applied == 1);
  LogPosition position{};
  bool appended = false;
  assert(driver->Submit(41, view.term, "large", position, [&](auto) { appended = true; }) == std::errc::message_size);
  assert(!appended && position.index == 0 && applied.empty() && disk.log.size() == 1);
  assert(!driver->Submit(42, view.term, "fits", position, [&](auto) { appended = true; }));
  assert(appended && position.index == 2 && applied == std::vector<std::string>{"fits"});
}

}  // namespace
}  // namespace quorumkit::raft::test

int main() {
  quorumkit::raft::test::ReadOnlyFollowers(true);
  quorumkit::raft::test::ReadOnlyFollowers(false);
  quorumkit::raft::test::BacktrackAppend(quorumkit::raft::test::ConflictReply::kHint, true);
  quorumkit::raft::test::BacktrackAppend(quorumkit::raft::test::ConflictReply::kHint, false);
  quorumkit::raft::test::BacktrackAppend(quorumkit::raft::test::ConflictReply::kNoHint, true);
  quorumkit::raft::test::BacktrackAppend(quorumkit::raft::test::ConflictReply::kOutOfRange, true);
  quorumkit::raft::test::IgnoreAppendReplyFromClosedDriver();
  quorumkit::raft::test::ReportReplicationErrors();
  quorumkit::raft::test::CountOnlyTheSentAppendPrefix();
  quorumkit::raft::test::CompleteOverlappingAppends(3, 0);
  quorumkit::raft::test::CompleteOverlappingAppends(4, 3);
  quorumkit::raft::test::DifferentFlightBudgets();
  quorumkit::raft::test::DrainAppendsBeforeSnapshotFallback();
  quorumkit::raft::test::BatchDataToTarget();
  quorumkit::raft::test::RejectOversizedProposal();
}
