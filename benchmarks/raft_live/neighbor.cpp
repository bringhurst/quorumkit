// Inject each delay at the worker that handles the neighboring file.
#include "neighbor.hpp"

#include <chrono>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace registry {
namespace host = quorumkit::braft;
using namespace std::chrono_literals;

namespace {
constexpr std::size_t kQueue = 8;
}  // namespace

Neighbor::Neighbor(std::string_view fault, const std::shared_ptr<host::LiveRuntime>& runtime,
                   const std::filesystem::path& root)
    : fault_(fault), address_(runtime->Address()), root_(root / "neighbor") {
  if (fault == "append") {
    OpenFollower(runtime);
    return;
  }

  if (fault != "snapshot" && fault != "frozen" && fault != "apply" && fault != "queue" && fault != "disk") {
    throw std::invalid_argument("choose snapshot, frozen, append, apply, queue or disk");
  }

  const auto peer = address_ + ":7";
  host::LiveReplica::Options options;
  options.replica = {
      .data_directory = root_, .group_id = "neighbor", .local_peer = peer, .snapshot_voters = {{peer}, {}}};
  options.driver.election_timeout_ms = 500;
  options.driver.election_jitter_ms = 0;
  options.driver.record_initial_voters = true;
  options.max_queued = kQueue;

  host::LiveReplica::Callbacks callbacks;
  callbacks.view = [this](const auto& view) {
    if (view.leader_ready && !leader_) {
      leader_ = true;
      elected_.set_value(view.status.hard_state.term);
    }
  };

  // Both writers wait for the same eight arrivals and save the same file.
  // Only the worker running the write changes.
  const auto capture = [this](const auto& path, auto& files) {
    Pause();
    std::ofstream out(path / "name");
    out << "Dave";
    out.close();
    files.push_back({"name", {}, {}, {}});
    return out ? std::error_code{} : std::make_error_code(std::errc::io_error);
  };

  if (fault_ == "frozen") {
    callbacks.freeze = [capture](uint64_t index, host::StagedSnapshot::Capture& write) {
      if (index != 1) {
        return std::make_error_code(std::errc::invalid_argument);
      }

      write = capture;
      return std::error_code{};
    };
  } else {
    callbacks.capture = capture;
  }

  callbacks.apply = [this](uint64_t index, const auto& record) {
    if (record.type == host::EntryType::kData) {
      if (fault_ == "apply") {
        Pause();
      }

      if (applied_ || index != 2 || record.payload != "Steve") {
        return std::make_error_code(std::errc::illegal_byte_sequence);
      }

      applied_ = true;
    }

    return std::error_code{};
  };
  callbacks.failed = [this](auto error) {
    stopped_ = error;
    if (fault_ == "disk") {
      paused_.set_value();
    }
  };

  std::error_code ec;
  replica_ = host::LiveReplica::Open(runtime, std::move(options), std::move(callbacks), ec);
  if (!replica_) {
    throw std::system_error(ec, "start the neighboring voter");
  }
}

Neighbor::~Neighbor() {
  // Unblock the worker even if a measured write threw on the caller.
  Release();
  replica_.reset();
}

void Neighbor::Pause() {
  auto ready = resume_.get_future();
  paused_.set_value();
  ready.wait();
}

void Neighbor::Release() {
  if (!released_) {
    released_ = true;
    resume_.set_value();
  }
}

void Neighbor::FillQueue() {
  // The worker is still inside Pause, so no caller can take a slot back.
  for (std::size_t i = 0; i < kQueue; ++i) {
    if (!replica_->Post([this](auto&, auto) { ++drained_; })) {
      throw std::runtime_error("could not fill the neighboring queue");
    }
  }

  if (replica_->Post([](auto&, auto) {})) {
    throw std::runtime_error("accepted work on a full queue");
  }
}

void Neighbor::HideSegment() {
  // Only this process owns the temporary stores. Move the open segment
  // out of the log so the next append fails before it can write a byte.
  for (const auto& entry : std::filesystem::directory_iterator(root_ / "log")) {
    if (entry.path().filename().string().starts_with("log_inprogress_")) {
      std::filesystem::rename(entry.path(), root_ / "offline");
      return;
    }
  }

  throw std::runtime_error("no open segment to take offline");
}

void Neighbor::Start() {
  auto paused = paused_.get_future();
  if (fault_ == "append") {
    SendAppend();
    if (paused.wait_for(10s) != std::future_status::ready ||
        acknowledged_.wait_for(0s) != std::future_status::timeout) {
      throw std::runtime_error("expected a pending append at the neighboring follower");
    }

    return;
  }

  auto election = elected_.get_future();
  if (election.wait_for(10s) != std::future_status::ready) {
    throw std::runtime_error("the neighboring voter never won the election");
  }

  bool accepted;
  if (fault_ == "snapshot" || fault_ == "frozen") {
    accepted = replica_->SaveSnapshot([this](auto ec) { saved_ = !ec; });
  } else if (fault_ == "queue") {
    accepted = replica_->Post([this](auto&, auto) { Pause(); });
  } else {
    if (fault_ == "disk") {
      HideSegment();
    }

    accepted = replica_->Post([this, term = election.get()](host::Driver& driver, host::TimeMs now) {
      quorumkit::raft::LogPosition position;
      const auto error = driver.Submit(now, term, "Steve", position);
      missing_ = error == std::errc::no_such_file_or_directory;
    });
  }

  if (!accepted || paused.wait_for(10s) != std::future_status::ready) {
    throw std::runtime_error("the neighboring voter never reached the fault");
  }

  if (fault_ == "queue") {
    FillQueue();
  }
}

void Neighbor::Check() {
  replica_->Join();
  const auto expected = fault_ == "disk" ? std::errc::no_such_file_or_directory : std::errc{};
  if (stopped_ != expected) {
    throw std::runtime_error("wrong disk error at the neighboring voter: " + stopped_.message());
  }

  if (fault_ == "append") {
    CheckAppend();
    return;
  }

  const bool snapshot = fault_ == "snapshot" || fault_ == "frozen";
  if (applied_ != (fault_ == "apply") || saved_ != snapshot || missing_ != (fault_ == "disk") ||
      drained_ != (fault_ == "queue" ? kQueue : 0)) {
    throw std::runtime_error("unexpected outcome at the neighboring voter");
  }

  if (saved_) {
    std::optional<host::PublishedSnapshot> snapshot;
    if (host::LoadLatestSnapshot(root_ / "snapshot", snapshot) || !snapshot || snapshot->manifest.index != 1) {
      throw std::runtime_error("missing snapshot of the opening entry");
    }

    std::string name;
    std::ifstream in(snapshot->directory / "name");
    if (!(in >> name) || name != "Dave") {
      throw std::runtime_error("the snapshot lost the original name");
    }
  }
}

}  // namespace registry
