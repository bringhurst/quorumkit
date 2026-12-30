// Alice queues 32 corrections at once. How long does each wait for the
// front desk to sync its log and apply the correction on a single voter?
#include <benchmark/benchmark.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "quorumkit/braft/driver.hpp"

namespace quorumkit::braft {
namespace {

using Clock = std::chrono::steady_clock;

void Check(std::error_code error) {
  if (error) {
    throw std::system_error(error);
  }
}

class Directory {
 public:
  Directory() {
    auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-raft-disk.XXXXXX").string();
    if (!mkdtemp(pattern.data())) {
      throw std::system_error(errno, std::generic_category());
    }

    root = pattern;
  }

  ~Directory() {
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
  }

  Directory(const Directory&) = delete;
  Directory& operator=(const Directory&) = delete;

  std::filesystem::path root;
};

constexpr int kBursts = 16;

void CorrectFiles(benchmark::State& state) {
  const auto count = static_cast<uint64_t>(state.range(0));
  const bool together = state.range(1) != 0;
  std::vector<std::string> commands;
  for (uint64_t i = 0; i < count; ++i) {
    auto command = std::to_string(1042 + i) + " Steve";
    command.resize(64, ' ');
    commands.push_back(std::move(command));
  }

  Directory directory;
  for (const auto* name : {"log", "raft_meta", "snapshot"}) {
    std::filesystem::create_directory(directory.root / name);
  }

  // The election's no-op takes index one. Leave the segment open across
  // bursts so each measured write goes to an existing file.
  uint64_t next = 2;
  Clock::time_point arrival;
  std::vector<double> latency;
  latency.reserve(kBursts * count);

  const auto apply = [&](uint64_t index, const StoredLogRecord& record) {
    if (record.type == EntryType::kData) {
      if (index != next || record.payload != commands[(next - 2) % count]) {
        throw std::runtime_error("wrong correction or index");
      }

      ++next;
      latency.push_back(std::chrono::duration<double, std::micro>(Clock::now() - arrival).count());
    }

    return std::error_code{};
  };

  const std::string local = "127.0.0.1:5000:0";
  const FollowerOptions office{
      .data_directory = directory.root, .group_id = "registry", .local_peer = local, .snapshot_voters = {{local}, {}}};
  std::error_code ec;
  auto driver = Driver::Open(office, {.election_jitter_ms = 0}, 0, apply, ec);
  Check(ec);
  Check(driver->Tick(1000));
  ReplicaView view;
  Check(driver->GetView(view));
  if (!view.leader_ready || view.applied != 1) {
    throw std::runtime_error("missing opening barrier");
  }

  // Both hosts start with the same queue and register every position.
  // Only the number of calls into the driver changes.
  std::vector<Driver::Proposal> queue;
  for (const auto& command : commands) {
    queue.push_back({view.status.hard_state.term, command});
  }

  uint64_t registered = next;
  const Driver::Appended appended = [&](raft::LogPosition position) {
    if (position.index != registered || position.term != view.status.hard_state.term) {
      throw std::runtime_error("wrong local position");
    }

    ++registered;
  };

  for (auto _ : state) {
    const auto first = next;
    raft::LogPosition last;
    arrival = Clock::now();
    if (together) {
      Check(driver->SubmitBatch(1000, queue, last, appended));
    } else {
      for (const auto& proposal : queue) {
        Check(driver->Submit(1000, proposal.expected_term, proposal.payload, last, appended));
      }
    }

    state.SetIterationTime(std::chrono::duration<double>(Clock::now() - arrival).count());

    if (next != first + count || next != registered || last.index + 1 != next) {
      throw std::runtime_error("missing correction");
    }
  }

  // All callers in a burst arrived together. Include the time each
  // correction spent behind earlier writes in the same queue.
  std::ranges::sort(latency);
  const auto percentile = [&](std::size_t p) { return latency.at((latency.size() * p + 99) / 100 - 1); };
  state.counters["p50_us"] = percentile(50);
  state.counters["p95_us"] = percentile(95);
  state.counters["p99_us"] = percentile(99);
  state.SetItemsProcessed(state.iterations() * count);
}

BENCHMARK(CorrectFiles)->Args({1, 0})->Args({1, 1})->Args({32, 0})->Args({32, 1})->Iterations(kBursts)->UseManualTime();

}  // namespace
}  // namespace quorumkit::braft
