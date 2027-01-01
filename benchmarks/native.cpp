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

BENCHMARK(CommitSuffix)->Arg(1)->Arg(8)->Arg(128)->Arg(1024)->Arg(16384);

// Alice's correction is the first entry in term 3. The new majority
// already has it. Does the old majority stop just before it or just after?
void JointCommit(benchmark::State& state) {
  const auto count = static_cast<uint64_t>(state.range(0));
  const uint64_t old = count / 2;
  constexpr LogPosition base{.term = 1, .index = 7};
  const auto boundary = base.index + old;
  const auto tip = base.index + count;
  constexpr HardState kBeforeElection{.term = 2, .voted_for = 0, .has_vote = false};
  auto leader = Replica::Create(kBeforeElection, {.term = 2, .index = boundary}).value();

  const std::array<uint64_t, 3> before{1, 2, 5};
  const std::array<uint64_t, 3> after{1, 3, 4};
  if (!leader.BeginCampaign({.voters = after, .old_voters = before}, 1, 3)) {
    throw std::runtime_error("failed to start joint election");
  }

  for (uint64_t voter : {2, 3}) {
    (void)leader.ReceiveVoteReply({.peer = voter, .request_term = 3, .term = 3, .granted = true});
  }

  std::vector<uint64_t> terms(old, 2);
  while (terms.size() < count) {
    if (!leader.AppendLocal(tip)) {
      throw std::runtime_error("failed to build joint suffix");
    }
    terms.push_back(3);
  }

  const bool saved = state.range(1) != 0;
  const Match matches[] = {{1, tip}, {2, boundary + saved}, {3, tip}};
  const auto expected = saved ? boundary + 1 : base.index;
  for (auto _ : state) {
    if (leader.LeaderCommit(base, terms, matches) != expected) {
      state.SkipWithError("wrong joint commit index");
      break;
    }
  }

  state.counters["term_bytes"] = terms.size() * sizeof(uint64_t);
}

BENCHMARK(JointCommit)
    ->Args({2, 0})
    ->Args({2, 1})
    ->Args({1024, 0})
    ->Args({1024, 1})
    ->Args({16384, 0})
    ->Args({16384, 1});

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
