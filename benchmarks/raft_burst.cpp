// How often does the front desk read one correction to send it to every
// voter? Queue a burst before returning the first replication reply.
#include <benchmark/benchmark.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "quorumkit/raft/driver.hpp"
#include "quorumkit/raft/volatile_storage.hpp"

namespace quorumkit::raft {
namespace {

void Check(std::error_code ec) {
  if (ec) {
    throw std::system_error(ec);
  }
}

struct Work {
  uint64_t reads = 0;
  uint64_t saves = 0;
  uint64_t requests = 0;
  uint64_t bytes = 0;
  uint64_t applied = 0;
  TimeMs ticks = 0;
};

// Count the leader's log calls. A save here updates memory. The disk
// benchmark has to measure the time a real sync takes separately.
class FrontDesk final : public VolatileStorage {
 public:
  FrontDesk(MemoryDisk& disk, Work& work) : VolatileStorage(disk), work_(work) {}

  std::error_code Read(uint64_t index, LogEntry& entry) const override {
    ++work_.reads;
    return VolatileStorage::Read(index, entry);
  }

  std::error_code ReplaceSuffix(uint64_t keep, std::span<const LogEntryView> entries) override {
    ++work_.saves;
    return VolatileStorage::ReplaceSuffix(keep, entries);
  }

 private:
  Work& work_;
};

class Offices {
 public:
  // Storage and application callbacks refer to this group's counters.
  Offices(const Offices&) = delete;
  Offices& operator=(const Offices&) = delete;

  Offices(std::size_t count, std::size_t flights, const std::vector<std::string>& commands) : commands_(commands) {
    std::vector<std::string> voters{"front", "north", "south", "east", "west"};
    voters.resize(count);

    const DriverOptions timing{.election_jitter_ms = 0, .max_append_flights = flights};
    for (const auto& name : voters) {
      auto& office = offices_[name];
      const bool front = name == "front";
      std::unique_ptr<Storage> storage;
      if (front) {
        storage = std::make_unique<FrontDesk>(office.disk, work_);
      } else {
        storage = std::make_unique<VolatileStorage>(office.disk);
      }

      const auto apply = [this, front](uint64_t index, const LogEntry& entry) {
        if (front && entry.kind == EntryKind::kData) {
          // The opening barrier occupies slot 1. Each correction after it
          // must reach the application once, in the order of submission.
          if (index != work_.applied + 2 || entry.data != commands_.at(work_.applied)) {
            throw std::runtime_error("wrong correction or position");
          }
          ++work_.applied;
        }
        return std::error_code{};
      };

      std::error_code ec;
      const ReplicaConfig config{.group_id = "registry", .local_peer = name, .initial_voters = {voters, {}}};
      office.driver = Driver::Open(config, timing, std::move(storage), {}, 0, apply, ec);
      Check(ec);
    }

    // Only the front desk's election timer fires. Deliver the pre-vote,
    // vote and opening barrier before timing any client work.
    leader_ = offices_.at("front").driver.get();
    Tick();
    for (int round = 0; round < 3; ++round) {
      Deliver();
    }
    if (leader_->AppliedIndex() != 1) {
      throw std::runtime_error("opening barrier did not commit");
    }
    work_ = {};
  }

  Work Submit() {
    const auto start = now_;
    for (uint64_t i = 0; i < commands_.size(); ++i) {
      LogPosition position;
      Check(leader_->Submit(now_, 1, commands_[i], position));
      if (position.index != i + 2 || position.term != 1) {
        throw std::runtime_error("wrong admission position");
      }
    }

    // The first flights are already queued. A heartbeat sends the rest
    // in one batch. Every burst fits in the default 128-entry limit.
    Deliver();
    if (work_.applied != commands_.size()) {
      Tick();
      Deliver();
    }
    work_.ticks = now_ - start;
    return work_;
  }

  // How many corrections has the front desk applied? The first half of
  // the readers are waiting. The rest arrive during the first round.
  uint64_t Read(std::span<uint64_t> answers, std::size_t limit) {
    const auto before = work_.requests;
    std::size_t waiting = answers.size() / 2;

    while (!answers.empty()) {
      // Freeze the callers before sending any requests. A voter who has
      // already replied cannot vouch for a read that arrives afterward.
      const auto batch = answers.first(std::min(limit, waiting));
      ReadQuorum round;
      Check(leader_->BeginReadQuorum(now_, 1, round));

      // The second wave has now arrived. Leave it in the queue until
      // this round ends and the owner takes another batch.
      answers = answers.subspan(batch.size());
      waiting = answers.size();
      Deliver();

      // A term change, a different voter list or an unapplied commit
      // prevents a reply. Serve every caller before the next driver event.
      Check(leader_->CheckReadQuorum(round));
      std::ranges::fill(batch, work_.applied);
    }

    return work_.requests - before;
  }

 private:
  void Tick() {
    now_ = leader_->NextDeadline().value();
    Check(leader_->Tick(now_));
  }

  void Deliver() {
    for (auto& [token, request] : leader_->TakeRequests()) {
      auto& receiver = *offices_.at(token.peer).driver;
      Reply reply;
      if (auto* vote = std::get_if<protocol::VoteRequest>(&request)) {
        protocol::VoteResponse response;
        Check(receiver.ReceiveVote(now_, *vote, token.kind == RequestKind::kPreVote, response));
        reply = response;
      } else {
        auto& append = std::get<protocol::AppendRequest>(request);
        ++work_.requests;
        for (const auto& entry : append.entries) {
          work_.bytes += entry.data.size();
        }

        AppendWrite job;
        Check(receiver.PrepareAppend(now_, std::move(append), job));
        protocol::AppendResponse response;
        Check(receiver.CompleteAppend(now_, std::move(job).Run(), response));
        if (!response.success) {
          throw std::runtime_error("follower rejected a contiguous batch");
        }
        reply = response;
      }
      Check(leader_->Complete(now_, token, &reply));
    }
  }

  struct Office {
    MemoryDisk disk;
    std::unique_ptr<Driver> driver;
  };

  const std::vector<std::string>& commands_;
  Work work_;
  std::map<std::string, Office> offices_;
  Driver* leader_ = nullptr;
  TimeMs now_ = 0;
};

void WriteBurst(benchmark::State& state) {
  using Clock = std::chrono::steady_clock;
  const auto voters = static_cast<uint64_t>(state.range(0));
  const auto count = static_cast<uint64_t>(state.range(1));
  const auto flights = static_cast<uint64_t>(state.range(2));
  const auto bytes = static_cast<uint64_t>(state.range(3));

  // Give each correction a different file number so reordering two
  // commands cannot pass the application check. Pad to the requested size.
  std::vector<std::string> commands;
  for (uint64_t i = 0; i < count; ++i) {
    auto correction = std::to_string(1042 + i) + " Steve";
    correction.resize(bytes, ' ');
    commands.push_back(std::move(correction));
  }

  const auto batches = std::min(count, flights) + (count > flights);
  const auto delay = voters > 1 && count > flights ? 100u : 0u;
  Work work;
  for (auto _ : state) {
    Offices group(voters, flights, commands);
    const auto start = Clock::now();
    work = group.Submit();
    state.SetIterationTime(std::chrono::duration<double>(Clock::now() - start).count());

    // One remote copy per follower, plus the local read for application.
    // No packet is lost or retried in this schedule.
    if (work.applied != count || work.saves != count || work.reads != voters * count ||
        work.bytes != (voters - 1) * count * bytes || work.requests != (voters - 1) * batches || work.ticks != delay) {
      state.SkipWithError("wrong burst work");
      break;
    }
  }

  state.SetItemsProcessed(state.iterations() * count);
  state.counters["log_reads"] = work.reads;
  state.counters["log_saves"] = work.saves;
  state.counters["append_requests"] = work.requests;
  state.counters["payload_bytes"] = work.bytes;
  state.counters["virtual_ms"] = work.ticks;
}

BENCHMARK(WriteBurst)
    ->Args({1, 1, 1, 64})
    ->Args({3, 1, 1, 64})
    ->Args({5, 1, 1, 64})
    ->Args({1, 64, 1, 64})
    ->Args({3, 64, 1, 64})
    ->Args({5, 64, 1, 64})
    ->Args({3, 64, 4, 64})
    ->Args({3, 64, 1, 4096})
    ->Args({5, 64, 4, 4096})
    ->UseManualTime();

// The same 64 readers arrive in two waves. Compare one round per call
// with a round shared by everyone already waiting for an answer.
void ReadBurst(benchmark::State& state) {
  using Clock = std::chrono::steady_clock;
  const auto voters = static_cast<uint64_t>(state.range(0));
  const auto limit = static_cast<uint64_t>(state.range(1));
  const std::vector<std::string> commands{"1042 Steve"};
  constexpr uint64_t count = 64;
  const auto rounds = count / std::min(limit, count / 2);

  for (auto _ : state) {
    Offices group(voters, 1, commands);
    group.Submit();
    std::vector<uint64_t> answers(count);

    const auto start = Clock::now();
    const auto requests = group.Read(answers, limit);
    state.SetIterationTime(std::chrono::duration<double>(Clock::now() - start).count());

    if (requests != (voters - 1) * rounds || !std::ranges::all_of(answers, [](auto answer) { return answer == 1; })) {
      state.SkipWithError("wrong quorum round count or reply");
      break;
    }
  }

  state.SetItemsProcessed(state.iterations() * count);
  state.counters["append_requests"] = (voters - 1) * rounds;
  state.counters["quorum_rounds"] = rounds;
}

BENCHMARK(ReadBurst)->Args({3, 1})->Args({3, 64})->Args({5, 1})->Args({5, 64})->UseManualTime();

}  // namespace
}  // namespace quorumkit::raft
