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
#include "quorumkit/braft/hard_state.hpp"
#include "quorumkit/braft/segment_log.hpp"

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

// One old term fills the log before the front desk restarts. Keep the
// file on disk and the page cache warm. No snapshot covers these entries.
class SavedLog {
 public:
  SavedLog(uint64_t count, std::size_t bytes) : command("1042 Dave") {
    for (const auto* name : {"log", "raft_meta", "snapshot"}) {
      std::filesystem::create_directory(directory.root / name);
    }

    command.resize(bytes, ' ');
    Check(SaveHardState(directory.root / "raft_meta", {.term = 1, .voted_for = local}));
    std::error_code ec;
    auto log = SegmentLog::Open(directory.root / "log", {}, ec);
    Check(ec);

    const std::vector<LogRecord> records(count, {.term = 1, .type = EntryType::kData, .payload = command});
    Check(log->ReplaceSuffix(0, records));

    // Count encoded log bytes, including the header and both checksums.
    // Exclude metadata files and filesystem read-ahead.
    for (const auto& file : std::filesystem::directory_iterator(directory.root / "log")) {
      if (file.path().filename() != "log_meta") {
        log_bytes += file.file_size();
      }
    }

    if (log_bytes != count * (24 + bytes)) {
      throw std::runtime_error("wrong segment size");
    }
  }

  Directory directory;
  const std::string local = "127.0.0.1:5000:0";
  std::string command;
  uint64_t log_bytes = 0;
};

// Measure the scan on its own. Every open checks the record bodies,
// rebuilds the term index and syncs the open segment and its directory.
void IndexLog(benchmark::State& state) {
  const auto count = state.range(0);
  const SavedLog saved(count, state.range(1));
  for (auto _ : state) {
    std::error_code ec;
    auto log = SegmentLog::Open(saved.directory.root / "log", {}, ec);
    Check(ec);
    if (log->FirstIndex() != 1 || log->LastIndex() != count || log->Term(count) != 1) {
      throw std::runtime_error("missing last term");
    }
  }

  state.counters["scan_bytes"] = saved.log_bytes;
  state.SetBytesProcessed(state.iterations() * saved.log_bytes);
}

// Time the first successful command after a restart. Give each repetition
// a fresh log so the previous election and correction never enter the scan.
void FirstCorrection(benchmark::State& state) {
  const auto count = static_cast<uint64_t>(state.range(0));
  const SavedLog saved(count, state.range(1));
  const FollowerOptions office{.data_directory = saved.directory.root,
                               .group_id = "registry",
                               .local_peer = saved.local,
                               .snapshot_voters = {{saved.local}, {}}};

  uint64_t seen = 0;
  uint64_t replay_bytes = 0;
  const auto apply = [&](uint64_t index, const StoredLogRecord& record) {
    if (record.type != EntryType::kData) {
      return std::error_code{};
    }

    ++seen;
    if (seen <= count) {
      if (seen != index || record.term != 1 || record.payload != saved.command) {
        throw std::runtime_error("wrong record during replay");
      }

      replay_bytes += 24 + record.payload.size();
    } else if (index != count + 2 || record.term != 2 || record.payload != "1042 Steve") {
      throw std::runtime_error("wrong correction after restart");
    }

    return std::error_code{};
  };

  for (auto _ : state) {
    std::error_code ec;
    const auto start = Clock::now();
    auto driver = Driver::Open(office, {.election_jitter_ms = 0}, 0, apply, ec);
    Check(ec);
    const auto opened = Clock::now();

    // Jump to the election timeout. The new leader commits a no-op at
    // count + 1. Applying that prefix must precede Alice's correction.
    Check(driver->Tick(1000));
    const auto ready = Clock::now();
    if (seen != count || replay_bytes != saved.log_bytes) {
      throw std::runtime_error("incomplete replay");
    }

    raft::LogPosition position;
    Check(driver->Submit(1000, 2, "1042 Steve", position));
    state.SetIterationTime(std::chrono::duration<double>(Clock::now() - start).count());
    if (seen != count + 1 || position.index != count + 2 || position.term != 2) {
      throw std::runtime_error("missing first reply");
    }

    state.counters["open_us"] = std::chrono::duration<double, std::micro>(opened - start).count();
    state.counters["elect_replay_us"] = std::chrono::duration<double, std::micro>(ready - opened).count();
  }

  state.counters["scan_bytes"] = saved.log_bytes;
  state.counters["replay_bytes"] = replay_bytes;
}

BENCHMARK(IndexLog)->Args({1024, 64})->Args({32768, 64})->Args({1024, 4096})->UseRealTime();
BENCHMARK(FirstCorrection)->Args({1024, 64})->Args({32768, 64})->Args({1024, 4096})->Iterations(1)->UseManualTime();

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
