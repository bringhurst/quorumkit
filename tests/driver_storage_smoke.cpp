#include <future>

#include "driver_fixture.hpp"

namespace quorumkit::test {
namespace {

void RecoverAfterVoteWriteFailure(bool vote_survives) {
  Disk disk;
  std::error_code ec;
  const auto open = [&](TimeMs now) {
    return Driver::Open(
        Config({"a", "b", "c"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, now,
        [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  };

  auto driver = open(0);
  assert(driver && !ec);
  disk.fail_vote = !vote_survives;
  disk.fail_vote_sync = vote_survives;

  const protocol::VoteRequest vote_b{.route = {.group = "g", .from = "b", .to = "a"}, .term = 1, .last_log = {}};
  protocol::VoteResponse reply{.term = 99, .granted = false, .previous_term = {}};
  assert(driver->ReceiveVote(1, vote_b, false, reply) == std::errc::io_error);
  assert(reply.term == 99 && !reply.granted);
  assert(disk.term_vote.term == (vote_survives ? 1 : 0));
  assert(driver->Tick(2) == std::errc::io_error && driver->TakeRequests().empty());
  driver.reset();

  disk.fail_vote = false;
  disk.fail_vote_sync = false;
  driver = open(3);
  assert(driver && !ec);

  auto vote_c = vote_b;
  vote_c.route.from = "c";
  assert(!driver->ReceiveVote(4, vote_c, false, reply));
  assert(reply.term == 1 && reply.granted == !vote_survives);
  assert(!driver->ReceiveVote(5, vote_b, false, reply));
  assert(reply.term == 1 && reply.granted == vote_survives);
}

void RecoverAfterSelfVoteWriteFailure(bool vote_survives) {
  const std::vector<std::string> old_voters{"a", "b", "c"};
  const VoterConfiguration joint{.peers = {"a", "d", "e"}, .old_peers = old_voters};
  Disk disk;
  disk.term_vote = {.term = 1, .voted_for = "b"};
  disk.log = {{.term = 1, .kind = EntryKind::kConfiguration, .data = {}, .voters = joint}};
  unsigned applied = 0;
  std::error_code ec;
  const auto open = [&](TimeMs now) {
    auto driver = Driver::Open(
        Config(old_voters), kTiming, std::make_unique<MemoryStorage>(disk), {}, now,
        [&](uint64_t, const LogEntry&) {
          ++applied;
          return std::error_code{};
        },
        ec);
    ReplicaView view;
    assert(driver && !ec && !driver->GetView(view) && view.role == Role::kFollower);
    assert(view.voters.peers == joint.peers && view.voters.old_peers == joint.old_peers &&
           view.configuration_index == 1);
    return driver;
  };

  auto driver = open(0);
  const auto pre_vote = [&](TimeMs now) {
    assert(!driver->Tick(now));
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 4);
    const Reply granted = protocol::VoteResponse{.term = disk.term_vote.term, .granted = true, .previous_term = {}};
    const auto vote = [&](std::string_view peer) {
      const auto it =
          std::ranges::find(requests, peer, [](const auto& request) { return std::string_view(request.token.peer); });
      assert(it != requests.end() && it->token.kind == RequestKind::kPreVote);
      const auto& request = std::get<protocol::VoteRequest>(it->request);
      assert(request.term == disk.term_vote.term + 1 && request.last_log.index == 1 && request.last_log.term == 1);
      return driver->Complete(now, it->token, &granted);
    };

    assert(!vote("b") && driver->TakeRequests().empty());
    return vote("d");
  };

  disk.fail_vote = !vote_survives;
  disk.fail_vote_sync = vote_survives;
  assert(pre_vote(40) == std::errc::io_error);
  assert(disk.term_vote.term == (vote_survives ? 2 : 1));
  assert(disk.term_vote.voted_for == (vote_survives ? "a" : "b"));
  assert(driver->Tick(41) == std::errc::io_error && driver->TakeRequests().empty());
  assert(disk.log.size() == 1 && applied == 0);
  driver.reset();

  disk.fail_vote = false;
  disk.fail_vote_sync = false;
  driver = open(42);
  const auto retry_term = disk.term_vote.term + 1;
  assert(!pre_vote(82));
  assert(disk.term_vote.term == retry_term && disk.term_vote.voted_for == "a");
  const auto requests = driver->TakeRequests();
  assert(requests.size() == 4);
  for (const auto& request : requests) {
    assert(request.token.kind == RequestKind::kVote && request.token.term == retry_term);
  }
  ReplicaView view;
  assert(!driver->GetView(view) && view.role == Role::kCandidate && !view.leader_ready);
  assert(disk.log.size() == 1 && applied == 0);
}

void RecoverAfterFollowerWriteFailure(bool record_survives) {
  Disk disk;
  auto applied = 0;
  const auto apply = [&](uint64_t index, const LogEntry& entry) {
    assert(index == 1 && entry.data == "x");
    ++applied;
    return std::error_code{};
  };
  std::error_code ec;
  disk.term_vote = {.term = 1, .voted_for = "b"};
  auto driver = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0, apply, ec);
  assert(driver && !ec);

  const protocol::AppendHeader append{
      .route = {.group = "g", .from = "b", .to = "a"}, .term = 2, .previous = {}, .leader_commit = 1};
  const LogEntryView entry{.term = 2, .kind = EntryKind::kData, .data = "x"};
  protocol::AppendResponse reply{.term = 99, .success = true, .last_index = {}};
  disk.fail_suffix = !record_survives;
  disk.fail_suffix_sync = record_survives;
  assert(driver->ReceiveAppend(5, append, std::span{&entry, 1}, reply) == std::errc::io_error);
  assert(reply.term == 99 && disk.term_vote.term == 2 && !disk.term_vote.voted_for && applied == 0);
  assert(disk.log.size() == (record_survives ? 1 : 0));
  assert(driver->Tick(6) == std::errc::io_error && driver->TakeRequests().empty());
  driver.reset();

  disk.fail_suffix = false;
  disk.fail_suffix_sync = false;
  driver = Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 7, apply, ec);
  assert(driver && !ec && applied == 0);

  // The term survived, but success depends on the log found at reopen.
  auto heartbeat = append;
  heartbeat.previous = {.term = 2, .index = 1};
  assert(!driver->ReceiveAppend(8, heartbeat, {}, reply));
  assert(reply.success == record_survives && reply.term == 2);
  assert(applied == (record_survives ? 1 : 0));

  assert(!driver->ReceiveAppend(9, append, std::span{&entry, 1}, reply));
  assert(reply.success && reply.term == 2 && applied == 1 && driver->AppliedIndex() == 1);
}

void RecoverAfterPartialFollowerRepair(std::size_t written) {
  Disk disk;
  disk.term_vote.term = 2;
  disk.log = {{.term = 1, .kind = EntryKind::kData, .data = "committed", .voters = {}},
              {.term = 1, .kind = EntryKind::kData, .data = "old", .voters = {}}};

  std::vector<std::string> applied;
  const auto apply = [&](uint64_t index, const LogEntry& entry) {
    assert(index == applied.size() + 1);
    applied.push_back(entry.data);
    return std::error_code{};
  };
  std::error_code ec;
  const auto open = [&](TimeMs now) {
    return Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, now, apply, ec);
  };
  auto driver = open(0);
  assert(driver && !ec);

  protocol::AppendHeader append{.route = {.group = "g", .from = "b", .to = "a"},
                                .term = 2,
                                .previous = {.term = 1, .index = 1},
                                .leader_commit = 1};
  protocol::AppendResponse reply{};
  assert(!driver->ReceiveAppend(1, append, {}, reply) && reply.success);
  assert(applied == std::vector<std::string>{"committed"});

  constexpr LogEntryView replacement[] = {{.term = 2, .kind = EntryKind::kData, .data = "new"},
                                          {.term = 2, .kind = EntryKind::kData, .data = "next"}};
  append.leader_commit = 3;
  disk.fail_suffix_after = written;
  reply = {.term = 99, .success = false, .last_index = 0};
  assert(driver->ReceiveAppend(2, append, replacement, reply) == std::errc::io_error);
  assert(reply.term == 99 && !reply.success && applied.size() == 1);
  assert(disk.log.size() == written + 1 && disk.log.front().data == "committed");
  assert(driver->Tick(3) == std::errc::io_error && driver->TakeRequests().empty());
  driver.reset();

  disk.fail_suffix_after.reset();
  applied.clear();
  driver = open(4);
  assert(driver && !ec && applied.empty());
  assert(!driver->ReceiveAppend(5, append, replacement, reply) && reply.success);
  assert((applied == std::vector<std::string>{"committed", "new", "next"}));
}

void RecoverVotersAfterInterruptedFinalAppend(bool final_survives) {
  const VoterConfiguration joint{.peers = {"d", "e", "f"}, .old_peers = {"a", "b", "c"}};
  Disk disk;
  disk.term_vote.term = 1;
  disk.log = {{.term = 1, .kind = EntryKind::kNoOp, .data = {}, .voters = {}},
              {.term = 1, .kind = EntryKind::kConfiguration, .data = {}, .voters = joint},
              {.term = 1, .kind = EntryKind::kNoOp, .data = {}, .voters = {}}};

  std::error_code ec;
  std::vector<uint64_t> applied;
  const auto open = [&](TimeMs now) {
    return Driver::Open(
        Config({"a", "b", "c"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, now,
        [&](uint64_t index, const LogEntry&) {
          applied.push_back(index);
          return std::error_code{};
        },
        ec);
  };
  auto driver = open(0);
  assert(driver && !ec);

  const protocol::AppendHeader append{.route = {.group = "g", .from = "d", .to = "a"},
                                      .term = 2,
                                      .previous = {.term = 1, .index = 2},
                                      .leader_commit = 4};
  const LogEntryView entries[] = {{.term = 2, .kind = EntryKind::kNoOp},
                                  {.term = 2, .kind = EntryKind::kConfiguration, .voters = joint.peers}};
  disk.fail_suffix_after = final_survives ? 2 : 1;
  protocol::AppendResponse reply{.term = 99, .success = false, .last_index = 0};
  assert(driver->ReceiveAppend(1, append, entries, reply) == std::errc::io_error);
  assert(reply.term == 99 && !reply.success && applied.empty());
  assert(driver->Tick(2) == std::errc::io_error && driver->TakeRequests().empty());
  driver.reset();

  disk.fail_suffix_after.reset();
  driver = open(3);
  assert(driver && !ec && applied.empty());
  ReplicaView view;
  assert(!driver->GetView(view));
  assert(view.voters.peers == joint.peers && view.configuration_index == (final_survives ? 4 : 2));
  assert(view.voters.old_peers == (final_survives ? std::vector<std::string>{} : joint.old_peers));

  assert(!driver->ReceiveAppend(4, append, entries, reply) && reply.success);
  assert(!driver->GetView(view) && view.configuration_index == 4 && !view.changing_voters);
  assert(view.voters.peers == joint.peers && view.voters.old_peers.empty());
  assert((applied == std::vector<uint64_t>{1, 2, 3, 4}));
}

void CompleteFollowerWriteOffThread() {
  Disk disk;
  disk.term_vote = {.term = 1, .voted_for = "b"};
  disk.fail_suffix_after = 1;
  std::vector<std::string> applied;
  const auto apply = [&](uint64_t index, const LogEntry& entry) {
    assert(index == applied.size() + 1);
    applied.push_back(entry.data);
    return std::error_code{};
  };

  std::error_code ec;
  const auto open = [&](TimeMs now) {
    return Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, now, apply, ec);
  };
  auto driver = open(0);
  assert(driver && !ec);

  const protocol::AppendRequest request{
      .header = {.route = {.group = "g", .from = "b", .to = "a"}, .term = 2, .previous = {}, .leader_commit = 2},
      .entries = {{.term = 2, .kind = EntryKind::kData, .data = "first", .voters = {}},
                  {.term = 2, .kind = EntryKind::kData, .data = "second", .voters = {}}}};
  AppendWrite write;
  assert(!driver->PrepareAppend(1, request, write));
  assert(disk.term_vote.term == 1 && disk.log.empty() && applied.empty());

  std::promise<void> entered;
  std::promise<void> resume;
  auto resumed = resume.get_future();
  disk.before_replace = [&] {
    assert(disk.term_vote.term == 2 && !disk.term_vote.voted_for);
    entered.set_value();
    resumed.wait();
  };
  auto io = std::async(std::launch::async, [job = std::move(write)]() mutable { return std::move(job).Run(); });
  entered.get_future().wait();
  const auto pending = std::errc::operation_in_progress;
  protocol::AppendResponse reply{.term = 99, .success = false, .last_index = 0};
  std::optional<AppliedData> data;
  assert(driver->Tick(400) == pending && driver->TakeRequests().empty() && !driver->NextDeadline());
  assert(driver->PrepareAppend(400, request, write) == pending);
  assert(driver->ReceiveAppend(400, request.header, {}, reply) == pending);
  assert(driver->ReadAppliedData(1, data) == pending && driver->SetReadOnly(true) == pending);
  assert(driver->CheckReadBarrier({}) == pending);
  assert(applied.empty() && reply.term == 99);
  resume.set_value();
  const auto failed = io.get();

  assert(driver->Tick(400) == pending && applied.empty());
  assert(driver->CompleteAppend(2, failed, reply) == std::errc::io_error);
  assert(reply.term == 99 && applied.empty() && disk.log.size() == 1 && disk.log.front().data == "first");
  assert(driver->Tick(3) == std::errc::io_error);
  driver.reset();

  disk.before_replace = {};
  disk.fail_suffix_after.reset();
  driver = open(4);
  assert(driver && !ec && !driver->PrepareAppend(5, request, write));
  assert(driver->CompleteAppend(400, failed, reply) == std::errc::invalid_argument);
  const auto done = std::move(write).Run();
  assert(disk.log.size() == 2 && applied.empty());
  assert(!driver->CompleteAppend(6, done, reply) && reply.success && reply.last_index == 2);
  assert((applied == std::vector<std::string>{"first", "second"}));
  assert(driver->CompleteAppend(7, done, reply) == std::errc::invalid_argument);

  auto canceled = request;
  canceled.header.term = 3;
  assert(!driver->PrepareAppend(7, std::move(canceled), write));
  const auto canceled_io = std::move(write).Cancel();
  assert(driver->CompleteAppend(8, canceled_io, reply) == std::errc::operation_canceled);
  assert(disk.term_vote.term == 2 && applied.size() == 2 && reply.term == 2);
}

void ReopenAfterFollowerApplyFailure(bool defer_write) {
  Disk disk;
  const auto error = std::make_error_code(std::errc::io_error);
  std::vector<std::string> applied;
  bool fail_apply = true;
  const auto apply = [&](uint64_t index, const LogEntry& entry) {
    assert(disk.log.size() == 2 && index == applied.size() + 1);
    if (index == 2 && fail_apply) {
      return error;
    }

    applied.push_back(entry.data);
    return std::error_code{};
  };
  std::error_code ec;
  const auto open = [&](TimeMs now) {
    return Driver::Open(Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, now, apply, ec);
  };
  auto driver = open(0);
  assert(driver && !ec);

  const protocol::AppendRequest request{
      .header = {.route = {.group = "g", .from = "b", .to = "a"}, .term = 2, .previous = {}, .leader_commit = 2},
      .entries = {{.term = 2, .kind = EntryKind::kData, .data = "first", .voters = {}},
                  {.term = 2, .kind = EntryKind::kData, .data = "second", .voters = {}}}};
  protocol::AppendResponse reply{.term = 99, .success = false, .last_index = 87};
  if (defer_write) {
    AppendWrite write;
    assert(!driver->PrepareAppend(1, request, write));
    const auto written = std::move(write).Run();
    assert(disk.log.size() == 2 && applied.empty());
    assert(driver->CompleteAppend(2, written, reply) == error);
  } else {
    std::vector<LogEntryView> entries;
    for (const auto& entry : request.entries) {
      entries.push_back({.term = entry.term, .kind = entry.kind, .data = entry.data});
    }

    assert(driver->ReceiveAppend(2, request.header, entries, reply) == error);
  }

  assert(reply.term == 99 && !reply.success && reply.last_index == 87);
  assert(applied == std::vector<std::string>{"first"} && driver->AppliedIndex() == 1);
  std::optional<AppliedData> data;
  assert(driver->ReadAppliedData(1, data) == error && !data);
  auto heartbeat = request.header;
  heartbeat.previous = {.term = 2, .index = 2};
  assert(driver->ReceiveAppend(3, heartbeat, {}, reply) == error);
  assert(driver->Tick(4) == error && driver->TakeRequests().empty());
  driver.reset();

  fail_apply = false;
  applied.clear();
  driver = open(5);
  assert(driver && !ec && driver->AppliedIndex() == 0 && applied.empty());
  assert(!driver->ReceiveAppend(6, heartbeat, {}, reply));
  assert(reply.success && reply.term == 2 && reply.last_index == 2);
  assert((applied == std::vector<std::string>{"first", "second"}) && driver->AppliedIndex() == 2);
}

void PinStoreWhileWriting() {
  Disk disk;
  bool closed = false;
  disk.on_close = [&] { closed = true; };
  std::promise<void> entered;
  std::promise<void> resume;
  auto resumed = resume.get_future();
  disk.before_replace = [&] {
    entered.set_value();
    resumed.wait();
  };

  std::error_code ec;
  auto driver = Driver::Open(
      Config(), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [](uint64_t, const LogEntry&) { return std::error_code{}; }, ec);
  assert(driver && !ec);

  AppendWrite write;
  assert(!driver->PrepareAppend(
      1,
      {.header = {.route = {.group = "g", .from = "b", .to = "a"}, .term = 1, .previous = {}, .leader_commit = 0},
       .entries = {{.term = 1, .kind = EntryKind::kNoOp, .data = {}, .voters = {}}}},
      write));
  auto io = std::async(std::launch::async, [job = std::move(write)]() mutable { return std::move(job).Run(); });
  entered.get_future().wait();
  driver.reset();
  assert(!closed);
  resume.set_value();
  (void)io.get();
  assert(closed && disk.log.size() == 1);
}

void RecoverAfterMembershipWriteFailure(bool final_entry, bool record_survives) {
  Disk disk;
  std::error_code ec;
  std::vector<uint64_t> applied;
  const auto open = [&](TimeMs now) {
    return Driver::Open(
        Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, now,
        [&](uint64_t index, const LogEntry&) {
          applied.push_back(index);
          return std::error_code{};
        },
        ec);
  };
  auto driver = open(0);
  assert(driver && !ec && !driver->Tick(40));
  assert(!driver->ChangeVoters(41, 1, {"b"}));
  const auto reply = [&](TimeMs now, bool success, uint64_t last) {
    const auto requests = driver->TakeRequests();
    assert(requests.size() == 1 && requests.front().token.peer == "b");
    const auto& append = std::get<protocol::AppendRequest>(requests.front().request);
    if (success) {
      assert(append.header.previous.index + append.entries.size() == last);
    }

    const Reply response = protocol::AppendResponse{.term = 1, .success = success, .last_index = last};
    return driver->Complete(now, requests.front().token, &response);
  };

  assert(!reply(41, false, 0) && !driver->Tick(51));
  if (final_entry) {
    assert(!reply(51, true, 1));
    assert(disk.log.size() == 2 && !driver->Tick(61));
  }

  disk.fail_suffix = !record_survives;
  disk.fail_suffix_sync = record_survives;
  const TimeMs now = final_entry ? 61 : 51;
  assert(reply(now, true, final_entry ? 2 : 1) == std::errc::io_error);
  assert(driver->Tick(now + 1) == std::errc::io_error && driver->TakeRequests().empty());
  assert(applied == std::vector<uint64_t>{1});
  driver.reset();

  disk.fail_suffix = false;
  disk.fail_suffix_sync = false;
  applied.clear();
  driver = open(now + 2);
  assert(driver && !ec && applied.empty());

  ReplicaView view;
  assert(!driver->GetView(view) && view.role == Role::kFollower);
  const bool has_joint = final_entry || record_survives;
  const bool has_final = final_entry && record_survives;
  const uint64_t last = has_final ? 3 : has_joint ? 2 : 1;
  assert(view.last_log.index == last && disk.log.size() == last);
  assert(view.configuration_index == (has_joint ? last : 0));
  assert(view.voters.peers == std::vector<std::string>{has_joint ? "b" : "a"});
  assert(view.voters.old_peers ==
         (has_joint && !has_final ? std::vector<std::string>{"a"} : std::vector<std::string>{}));
}

void RecoverAfterProposalWriteFailure(bool record_survives) {
  Disk disk;
  std::error_code ec;
  std::vector<std::string> applied;
  const auto apply = [&](uint64_t, const LogEntry& entry) {
    if (entry.kind == EntryKind::kData) {
      applied.push_back(entry.data);
    }

    return std::error_code{};
  };
  auto open = [&](TimeMs now) {
    return Driver::Open(Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, now, apply, ec);
  };

  auto driver = open(0);
  assert(driver && !ec && !driver->Tick(40));
  disk.fail_suffix = !record_survives;
  disk.fail_suffix_sync = record_survives;

  LogPosition position{};
  bool appended = false;
  assert(driver->Submit(41, 1, "uncertain", position, [&](auto) { appended = true; }) == std::errc::io_error);
  assert(!appended && position.index == 0 && applied.empty());
  assert(driver->Tick(42) == std::errc::io_error && driver->TakeRequests().empty());
  assert(disk.log.size() == (record_survives ? 2 : 1));
  driver.reset();

  disk.fail_suffix = false;
  disk.fail_suffix_sync = false;
  driver = open(43);
  assert(driver && !ec && applied.empty());
  assert(!driver->Tick(83) && disk.term_vote.term == 2);
  const auto recovered = record_survives ? std::vector<std::string>{"uncertain"} : std::vector<std::string>{};
  assert(applied == recovered);

  assert(!driver->Submit(84, 2, "next", position));
  assert(applied.size() == recovered.size() + 1 && applied.back() == "next");
}

void AppendedBeforeApplyFailure() {
  Disk disk;
  bool appended = false;
  std::error_code ec;
  auto driver = Driver::Open(
      Config({"a"}), kTiming, std::make_unique<MemoryStorage>(disk), {}, 0,
      [&](uint64_t index, const LogEntry& entry) {
        if (entry.kind == EntryKind::kNoOp) {
          return std::error_code{};
        }

        assert(appended && index == 2 && entry.data == "fail");
        return std::make_error_code(std::errc::io_error);
      },
      ec);
  assert(driver && !ec && !driver->Tick(40));
  ReplicaView view;
  assert(!driver->GetView(view) && view.role == Role::kLeader && view.leader_ready && view.applied == 1);

  LogPosition position;
  const auto result = driver->Submit(41, view.term, "fail", position, [&](LogPosition stored) {
    assert(stored.index == 2 && disk.log.size() == 2 && disk.log.back().data == "fail");
    appended = true;
  });
  assert(result == std::errc::io_error && appended);
  assert(driver->AppliedIndex() == 1 && driver->GetView(view) == result && driver->TakeRequests().empty());

  std::optional<AppliedData> applied;
  assert(driver->ReadAppliedData(2, applied) == result);
}

}  // namespace
}  // namespace quorumkit::test

int main() {
  quorumkit::test::RecoverAfterVoteWriteFailure(false);
  quorumkit::test::RecoverAfterVoteWriteFailure(true);
  quorumkit::test::RecoverAfterSelfVoteWriteFailure(false);
  quorumkit::test::RecoverAfterSelfVoteWriteFailure(true);
  quorumkit::test::RecoverAfterFollowerWriteFailure(false);
  quorumkit::test::RecoverAfterFollowerWriteFailure(true);
  quorumkit::test::RecoverAfterPartialFollowerRepair(0);
  quorumkit::test::RecoverAfterPartialFollowerRepair(1);
  quorumkit::test::RecoverVotersAfterInterruptedFinalAppend(false);
  quorumkit::test::RecoverVotersAfterInterruptedFinalAppend(true);
  quorumkit::test::CompleteFollowerWriteOffThread();
  quorumkit::test::ReopenAfterFollowerApplyFailure(false);
  quorumkit::test::ReopenAfterFollowerApplyFailure(true);
  quorumkit::test::PinStoreWhileWriting();
  for (const bool final_entry : {false, true}) {
    quorumkit::test::RecoverAfterMembershipWriteFailure(final_entry, false);
    quorumkit::test::RecoverAfterMembershipWriteFailure(final_entry, true);
  }
  quorumkit::test::RecoverAfterProposalWriteFailure(false);
  quorumkit::test::RecoverAfterProposalWriteFailure(true);
  quorumkit::test::AppendedBeforeApplyFailure();
}
