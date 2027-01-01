// How long does the last district wait when districts share three offices?
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "neighbor.hpp"
#include "quorumkit/braft/live_replica.hpp"

namespace {

using namespace std::chrono_literals;
namespace host = quorumkit::braft;
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
using Runtime = std::shared_ptr<host::LiveRuntime>;

constexpr std::size_t kSlots = 32;
constexpr std::size_t kVoters = 3;
constexpr auto kHeartbeat = 50ms;

// Every district gets the same three voter IDs. Only the group name
// distinguishes their routes. Include it in the bytes each voter checks.
class District {
 public:
  District(std::string name, std::size_t front) : name_(std::move(name)), front_(front) {
    for (std::size_t i = 0; i <= kSlots; ++i) {
      calls_[i].command = name_ + " " + std::to_string(i) + (i ? " Steve" : " Dave");
    }
  }

  // Voter zero leads each district. Rotate its physical office so the
  // same worker can lead one group and follow another.
  std::size_t Office(std::size_t voter) const { return (front_ + voter) % kVoters; }

  // Measure arrivals at the listener. Translate the office back to
  // this district's voter number before updating its follower counters.
  void Arrived(std::size_t office) {
    const auto voter = (office + kVoters - front_) % kVoters;
    if (!voter) {
      return;
    }

    std::scoped_lock lock(mutex_);
    if (measuring_) {
      const auto now = Clock::now();
      gap_ = std::max(gap_, now - heard_[voter]);
      heard_[voter] = now;
      ++packets_;
    }
  }

  std::unique_ptr<host::LiveReplica> Open(const Runtime& runtime, std::size_t voter,
                                          const std::vector<std::string>& peers, const std::filesystem::path& root) {
    host::LiveReplica::Options options;
    options.replica = {.data_directory = root / (name_ + "-" + std::to_string(voter)),
                       .group_id = name_,
                       .local_peer = peers[Office(voter)],
                       .snapshot_voters = {peers, {}}};
    options.driver.heartbeat_ms = kHeartbeat.count();
    options.driver.election_timeout_ms = voter ? 5000 : 1000;
    options.driver.election_jitter_ms = 0;
    options.driver.record_initial_voters = true;
    options.max_queued = 64;

    host::LiveReplica::Callbacks callbacks;
    callbacks.view = [this, voter](const auto& view) { Observe(voter, view); };
    callbacks.failed = [this, voter](auto error) {
      Fail("voter " + std::to_string(voter) + " stopped: " + error.message());
    };
    callbacks.timer = [this](host::TimeMs due, host::TimeMs started) {
      std::scoped_lock lock(mutex_);
      if (measuring_) {
        ++wakeups_;
        late_ms_ = std::max(late_ms_, started - due);
      }
    };

    callbacks.apply = [this, voter](uint64_t index, const auto& entry) {
      if (entry.type == host::EntryType::kData) {
        Applied(voter, index, entry.payload);
      }

      return std::error_code{};
    };

    std::error_code error;
    auto replica = host::LiveReplica::Open(runtime, std::move(options), std::move(callbacks), error);
    if (!replica) {
      throw std::system_error(error, "open " + name_);
    }

    return replica;
  }

  void WaitForLeader() {
    Wait([&] { return term_ != 0; });
  }

  // Post at the scheduled time even when earlier writes still need a
  // quorum. A refused submission invalidates this sample.
  void Post(host::LiveReplica& leader, Time arrival) {
    const auto index = issued_++;
    {
      std::scoped_lock lock(mutex_);
      calls_.at(index).arrival = arrival;
      peak_ = std::max(peak_, ++queued_);
    }

    const auto write = [this, index](host::Driver& driver, host::TimeMs now) {
      auto& call = calls_[index];
      {
        std::scoped_lock lock(mutex_);
        --queued_;
        call.started = Clock::now();
      }

      quorumkit::raft::LogPosition position;
      if (auto error = driver.Submit(now, term_, call.command, position)) {
        Fail("submit call " + std::to_string(index) + ": " + error.message());
      } else if (position.term != term_ || position.index != index + 2) {
        Fail("wrong position for call " + std::to_string(index));
      }
    };
    if (!leader.Post(write)) {
      throw std::runtime_error("queue full at " + name_);
    }
  }

  void Drain() {
    Wait([&] { return std::ranges::all_of(applied_, [&](auto count) { return count == issued_; }); });
  }

  void Begin(Time start) {
    std::scoped_lock lock(mutex_);
    heard_.fill(start);
    peak_ = 0;
    measuring_ = true;
  }

  void End(Time end) {
    std::scoped_lock lock(mutex_);
    measuring_ = false;
    for (std::size_t i = 1; i < kVoters; ++i) {
      gap_ = std::max(gap_, end - heard_[i]);
    }
  }

  // Report only after joining all voters. A failed callback can arrive
  // after the last application and must still fail the run.
  void Report() const {
    CheckFailure();
    if (queued_ || !std::ranges::all_of(applied_, [&](auto count) { return count == issued_; })) {
      throw std::runtime_error("unfinished work in " + name_);
    }

    Clock::duration delay{}, latency{};
    for (std::size_t i = 1; i < issued_; ++i) {
      const auto& call = calls_[i];
      if (call.started < call.arrival || call.reply < call.started) {
        throw std::runtime_error("invalid reply order in " + name_);
      }

      delay = std::max(delay, call.started - call.arrival);
      latency = std::max(latency, call.reply - call.arrival);
    }

    const auto us = [](auto duration) {
      return std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
    };
    std::cout << name_ << " calls=" << issued_ - 1 << " peak_queue=" << peak_ << " max_wait_us=" << us(delay)
              << " max_reply_us=" << us(latency) << " events=" << events_ << " appends=" << packets_
              << " max_gap_us=" << us(gap_) << " election_timeouts=" << elections_ << " wakeups=" << wakeups_
              << " max_late_ms=" << late_ms_ << '\n';
  }

 private:
  void Observe(std::size_t voter, const host::ReplicaView& view) {
    std::scoped_lock lock(mutex_);
    const auto& status = view.status;
    if (measuring_) {
      ++events_;

      // A follower can start a pre-vote without advancing its term.
      if (status.pre_vote_term && status.pre_vote_round != round_[voter]) {
        ++elections_;
      }
    }

    round_[voter] = status.pre_vote_round;
    if (!view.leader_ready) {
      if (!voter && term_ && status.role != QUORUMKIT_RAFT_LEADER) {
        Stop("lost leadership in term " + std::to_string(term_));
      }

      return;
    }

    if (voter || (term_ && term_ != status.hard_state.term)) {
      Stop("new leader at voter " + std::to_string(voter) + " in term " + std::to_string(status.hard_state.term));
    } else if (!term_) {
      // Once published, this term stays fixed until all workers join.
      term_ = status.hard_state.term;
    } else {
      return;
    }

    changed_.notify_one();
  }

  void Applied(std::size_t voter, uint64_t index, std::string_view payload) {
    std::scoped_lock lock(mutex_);
    const auto i = applied_[voter]++;
    if (i >= calls_.size() || index != i + 2 || payload != calls_[i].command) {
      Stop("wrong command at voter " + std::to_string(voter) + " index " + std::to_string(index));
    } else if (!voter) {
      calls_[i].reply = Clock::now();
    }

    changed_.notify_one();
  }

  // Save the first cause under the district lock. A lost election can
  // also make every later command fail its term check.
  void Stop(std::string reason) {
    if (failure_.empty()) {
      failure_ = std::move(reason);
      changed_.notify_one();
    }
  }

  void Fail(std::string reason) {
    std::scoped_lock lock(mutex_);
    Stop(std::move(reason));
  }

  void CheckFailure() const {
    if (!failure_.empty()) {
      throw std::runtime_error(name_ + ": " + failure_ + ", longest timer delay " + std::to_string(late_ms_) + " ms");
    }
  }

  void Wait(const auto& ready) {
    std::unique_lock lock(mutex_);
    if (!changed_.wait_for(lock, 10s, [&] { return !failure_.empty() || ready(); })) {
      throw std::runtime_error("timed out in " + name_);
    }

    CheckFailure();
  }

  struct Call {
    std::string command;
    Time arrival, started, reply;
  };

  const std::string name_;
  const std::size_t front_;
  std::array<Call, kSlots + 1> calls_{};
  std::size_t issued_ = 0;
  std::mutex mutex_;
  std::condition_variable changed_;
  std::string failure_;
  bool measuring_ = false;
  uint64_t term_ = 0;
  std::array<uint64_t, kVoters> round_{};
  std::array<std::size_t, kVoters> applied_{};
  std::array<Time, kVoters> heard_{};
  Clock::duration gap_{};
  host::TimeMs late_ms_ = 0;
  std::size_t queued_ = 0, peak_ = 0;
  std::size_t events_ = 0, packets_ = 0, elections_ = 0, wakeups_ = 0;
};

std::size_t Number(std::string_view input, std::size_t maximum) {
  std::size_t value;
  const auto end = input.data() + input.size();
  const auto [last, error] = std::from_chars(input.data(), end, value);
  if (last != end || error != std::errc{} || !value || value > maximum) {
    throw std::invalid_argument("expected a number from 1 to " + std::to_string(maximum));
  }

  return value;
}

long PeakKiB() {
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage)) {
    throw std::system_error(errno, std::generic_category());
  }

#ifdef __APPLE__
  return usage.ru_maxrss / 1024;
#else
  return usage.ru_maxrss;
#endif
}

// Destroy all replicas and listeners before deleting files or releasing
// the state captured by their callbacks, including on a failed sample.
struct Stores {
  std::filesystem::path root;
  ~Stores() {
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
  }
};

struct Workers {
  std::size_t replicas;
  std::size_t appends;
};

// Build the directory before opening any listener. Every RPC worker
// reads the same map until the last listener closes.
Runtime Listen(std::map<std::string, District>& directory, std::size_t office, Workers workers) {
  const auto authorize = [&directory, office](host::RpcMethod method, const host::RpcAddress& address) {
    if (address.remote_ip != "127.0.0.1") {
      return false;
    }

    // The neighboring follower receives one append on the front desk's
    // listener. Keep it out of the measured districts' packet counts.
    if (address.group == "neighbor") {
      return office == 0 && method == host::RpcMethod::kAppendEntries;
    }

    auto group = directory.find(address.group);
    if (group == directory.end()) {
      return false;
    }

    if (method == host::RpcMethod::kAppendEntries) {
      group->second.Arrived(office);
    }

    return true;
  };

  std::error_code ec;
  auto runtime = host::LiveRuntime::Start({.listen = "127.0.0.1:0",
                                           .authorize = authorize,
                                           .replica_workers = workers.replicas,
                                           .append_workers = workers.appends},
                                          ec);
  if (!runtime) {
    throw std::system_error(ec, "start brpc");
  }

  return runtime;
}

void Run(std::size_t count, Workers workers, std::string_view mode, std::chrono::milliseconds interval,
         std::string_view fault, bool spread) {
  auto path = (std::filesystem::temp_directory_path() / "quorumkit-districts.XXXXXX").string();
  if (!mkdtemp(path.data())) {
    throw std::system_error(errno, std::generic_category());
  }

  Stores disk{path};

  std::map<std::string, District> directory;
  std::vector<District*> groups;
  for (std::size_t i = 0; i < count; ++i) {
    const auto name = "district-" + std::to_string(i);
    groups.push_back(&directory.try_emplace(name, name, spread ? i % kVoters : 0).first->second);
  }

  std::array<Runtime, kVoters> offices;
  std::vector<std::string> peers;
  for (std::size_t i = 0; i < kVoters; ++i) {
    offices[i] = Listen(directory, i, workers);
    peers.push_back(offices[i]->Address() + ":7");
  }

  const auto base = PeakKiB();
  std::vector<std::array<std::unique_ptr<host::LiveReplica>, kVoters>> replicas(count);

  // Open districts in the same order at every office. Changing the
  // leader leaves each district on the same worker in both runs.
  for (std::size_t i = 0; i < count; ++i) {
    for (auto voter = kVoters; voter-- > 0;) {
      const auto office = groups[i]->Office(voter);
      replicas[i][voter] = groups[i]->Open(offices[office], voter, peers, disk.root);
    }
  }

  for (std::size_t i = 0; i < count; ++i) {
    groups[i]->WaitForLeader();
    groups[i]->Post(*replicas[i][0], Clock::now());
  }

  for (auto* group : groups) {
    group->Drain();
  }

  // Open the neighbor last. With one worker both districts run on the
  // same thread. Release it before any replica joins, including on failure.
  std::unique_ptr<registry::Neighbor> neighbor;
  if (!fault.empty()) {
    neighbor = std::make_unique<registry::Neighbor>(fault, offices.front(), disk.root);
    neighbor->Start();
  }

  const auto start = Clock::now();
  for (auto* group : groups) {
    group->Begin(start);
  }

  // Keep arrival times fixed even if the previous writes are still in
  // flight. In hot mode send one call to the last district halfway through.
  for (std::size_t slot = 0; slot < kSlots; ++slot) {
    const Time arrival = start + interval * slot;
    std::this_thread::sleep_until(arrival);
    if (neighbor && slot == 8) {
      neighbor->Release();
    }

    const auto write = [&](std::size_t i) { groups[i]->Post(*replicas[i][0], arrival); };
    if (mode == "each") {
      for (std::size_t i = 0; i < count; ++i) {
        write(i);
      }
    } else if (mode == "total") {
      write(slot % count);
    } else {
      write(slot == kSlots / 2 ? count - 1 : 0);
    }
  }

  std::this_thread::sleep_until(start + kSlots * interval);
  for (auto* group : groups) {
    group->Drain();
  }

  const auto end = Clock::now();
  for (auto* group : groups) {
    group->End(end);
  }

  const auto peak = PeakKiB();
  const auto open_groups = count + (neighbor ? 1 : 0);
  if (neighbor) {
    neighbor->Check();
    neighbor.reset();
  }

  replicas.clear();
  offices = {};

  std::cout << "groups=" << count << " workers=" << workers.replicas << " mode=" << mode
            << " interval_ms=" << interval.count() << " neighbor=" << (fault.empty() ? "none" : fault)
            << " append_workers=" << workers.appends << " leaders=" << (spread ? "spread" : "first")
            << " elapsed_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count()
            << " peak_kib=" << peak << " growth_kib_per_group=" << (peak - base) / open_groups << '\n';
  for (auto* group : groups) {
    group->Report();
  }
}

}  // namespace

int main(int argc, char** argv) try {
  std::size_t appends = 0;
  if (argc >= 3 && std::string_view(argv[argc - 2]) == "--append-workers") {
    appends = Number(argv[argc - 1], kSlots);
    argc -= 2;
  }

  if (argc != 5 && argc != 6) {
    throw std::invalid_argument(
        "usage: raft_groups groups workers total/each/hot interval_ms [fault|--spread] [--append-workers count]");
  }

  const std::string_view mode = argv[3];
  if (mode != "total" && mode != "each" && mode != "hot") {
    throw std::invalid_argument("choose total, each or hot");
  }

  const auto count = Number(argv[1], kSlots);
  const bool spread = argc == 6 && std::string_view(argv[5]) == "--spread";
  const std::string_view fault = argc == 6 && !spread ? argv[5] : "";
  if (argc == 6 && !spread && (fault.empty() || count != 1 || mode != "total")) {
    throw std::invalid_argument("use one measured district and total mode with a neighbor");
  }

  const Workers workers{.replicas = Number(argv[2], kSlots), .appends = appends};
  Run(count, workers, mode, std::chrono::milliseconds(Number(argv[4], 1000)), fault, spread);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
