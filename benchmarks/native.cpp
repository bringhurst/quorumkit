#include <benchmark/benchmark.h>

#include <array>
#include <chrono>
#include <numeric>
#include <stdexcept>
#include <utility>

#include "memory_storage.hpp"
#include "quorumkit/raft/driver.hpp"
#include "quorumkit/raft/replica.hpp"

namespace quorumkit::raft {
namespace {

void Check(std::error_code ec) {
  if (ec) {
    throw std::system_error(ec);
  }
}

// A follower has no leader quorum to count. The C binding still allocates
// the Lean array, boxes each peer ID and releases the array on return.
void ContactArray(benchmark::State& state) {
  auto follower = Replica::Create({}, {}).value();
  std::vector<uint64_t> contacts(state.range(0));
  std::iota(contacts.begin(), contacts.end(), uint64_t{1});

  for (auto _ : state) {
    if (follower.HasLeaderQuorum(contacts)) {
      state.SkipWithError("follower reported a leader quorum");
      break;
    }
  }
}

BENCHMARK(ContactArray)->Arg(0)->Arg(16)->Arg(1024)->Arg(16384);

// Repeat the same commit decision with a majority through half the suffix.
void CommitSuffix(benchmark::State& state) {
  const auto count = static_cast<uint64_t>(state.range(0));
  const std::array<uint64_t, 3> voters{1, 2, 3};
  auto leader = Replica::Create({}, {}).value();
  if (!leader.BeginCampaign({.voters = voters}, 1, 1)) {
    throw std::runtime_error("failed to start election");
  }

  const auto elected = leader.ReceiveVoteReply({.peer = 2, .request_term = 1, .term = 1, .granted = true});
  if (elected.role != QUORUMKIT_RAFT_LEADER) {
    throw std::runtime_error("election failed");
  }

  const std::vector<uint64_t> terms(count, 1);
  const Match matches[] = {{1, count}, {2, count / 2}, {3, 0}};
  for (uint64_t i = 0; i < count; ++i) {
    if (!leader.AppendLocal(count)) {
      throw std::runtime_error("failed to build suffix");
    }
  }

  for (auto _ : state) {
    if (leader.LeaderCommit({}, terms, matches) != count / 2) {
      state.SkipWithError("unexpected commit index");
      break;
    }
  }
}

BENCHMARK(CommitSuffix)->Arg(128)->Arg(1024)->Arg(16384);

std::unique_ptr<Driver> Open(test::Disk& disk, const std::string& peer) {
  const ReplicaConfig config{.group_id = "g", .local_peer = peer, .initial_voters = {{"a", "b"}, {}}};
  const DriverOptions options{.election_jitter_ms = 0, .max_entries_per_append = 128};
  const auto apply = [](uint64_t, const LogEntry&) { return std::error_code{}; };

  std::error_code ec;
  auto driver = Driver::Open(config, options, std::make_unique<test::MemoryStorage>(disk), {}, 0, apply, ec);
  Check(ec);

  return driver;
}

OutboundRequest TakeRequest(Driver& leader) {
  auto requests = leader.TakeRequests();
  if (requests.size() != 1) {
    throw std::runtime_error("expected one request to the follower");
  }

  return std::move(requests.front());
}

void Elect(Driver& leader, Driver& follower, TimeMs now) {
  Check(leader.Tick(now));
  for (bool pre_vote : {true, false}) {
    const auto request = TakeRequest(leader);
    protocol::VoteResponse vote;
    Check(follower.ReceiveVote(now, std::get<protocol::VoteRequest>(request.request), pre_vote, vote));

    const Reply reply = vote;
    Check(leader.Complete(now, request.token, &reply));
  }
}

// Start with the first probe at the log tip. Finish when the follower
// applies the new leader's opening no-op after all the data entries.
void CatchUp(Driver& leader, Driver& follower, TimeMs now, uint64_t tip) {
  for (uint64_t attempt = 0; attempt < tip + 2; ++attempt) {
    auto request = TakeRequest(leader);
    AppendWrite write;
    Check(follower.PrepareAppend(now, std::get<protocol::AppendRequest>(std::move(request.request)), write));

    protocol::AppendResponse response;
    Check(follower.CompleteAppend(now, std::move(write).Run(), response));
    const Reply reply = response;
    Check(leader.Complete(now, request.token, &reply));

    if (follower.AppliedIndex() == tip && leader.AppliedIndex() == tip) {
      return;
    }

    now = leader.NextDeadline().value();
    Check(leader.Tick(now));
  }

  throw std::runtime_error("follower failed to catch up");
}

void FollowerCatchUp(benchmark::State& state) {
  using Clock = std::chrono::steady_clock;
  const auto count = static_cast<uint64_t>(state.range(0));
  const LogEntry entry{.term = 1, .kind = EntryKind::kData, .data = std::string(64, 'x'), .voters = {}};

  for (auto _ : state) {
    test::Disk a, b;
    a.term_vote.term = 1;
    a.log.assign(count, entry);

    auto leader = Open(a, "a");
    auto follower = Open(b, "b");
    const auto now = leader->NextDeadline().value();
    Elect(*leader, *follower, now);

    const auto start = Clock::now();
    CatchUp(*leader, *follower, now, count + 1);
    state.SetIterationTime(std::chrono::duration<double>(Clock::now() - start).count());
  }
}

BENCHMARK(FollowerCatchUp)->Arg(128)->Arg(1024)->Arg(4096)->UseManualTime();

}  // namespace
}  // namespace quorumkit::raft
