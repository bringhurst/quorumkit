#include "schedule.hpp"

#include <algorithm>
#include <utility>

namespace quorumkit::raft::simulation {

// The leader goes dark just as the front desk saves Steve. What survives?
// Give each voter a driver and a disk. Restart the application from its
// initial state and replay committed commands in log order (Raft, §5.3).
void Check(std::error_code error) {
  if (error) {
    throw std::system_error(error);
  }
}

ReplicaView Voter::View() const {
  ReplicaView view;
  Check(driver->GetView(view));
  return view;
}

const LogEntry* Voter::Command(LogPosition position) const {
  if (position.index < disk.first || position.index > driver->AppliedIndex()) {
    return nullptr;
  }

  const auto offset = position.index - disk.first;
  if (offset >= disk.log.size()) {
    return nullptr;
  }
  const auto& entry = disk.log[offset];
  return entry.term == position.term && entry.kind == EntryKind::kData ? &entry : nullptr;
}

bool Voter::Applied(LogPosition position) const {
  // An earlier commit can be covered by a snapshot. Only the driver
  // knows the term at the cut and how far this voter has applied.
  if (driver->CheckApplied("simulation", position)) {
    return false;
  }
  return position.index < disk.first || Command(position) != nullptr;
}

bool Voter::Matches(LogPosition position, std::string_view command) const {
  // Coverage alone cannot establish which command won a new proposal.
  const auto* entry = Command(position);
  return entry && entry->data == command;
}

Schedule::Schedule(size_t count, uint64_t seed) : voters(count), elections_(seed), network_(~seed) {
  for (size_t peer = 0; peer < count; ++peer) {
    names_.push_back(std::to_string(peer));
  }

  for (size_t peer = 0; peer < count; ++peer) {
    Start(peer);
  }
}

std::error_code Schedule::Save(size_t peer, std::string state) {
  auto& voter = voters.at(peer);
  if (restore_ || !applied.empty() || !voter.driver) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  // Publish a complete generation before the driver removes any entries.
  // A packet in flight can still own the previous image.
  return voter.driver->SaveSnapshot(Now(), [&](const SnapshotMetadata& metadata) {
    voter.published = std::make_shared<const Image>(Image{metadata, std::move(state)});
    return SnapshotPublication{.error = {}, .published = true};
  });
}

void Schedule::Crash(size_t peer) {
  voters.at(peer).driver.reset();
  if (restore_ && restore_->ticket.peer == peer) {
    restore_.reset();
  }
}

void Schedule::Start(size_t peer) {
  auto& voter = voters.at(peer);
  if (restore_ || voter.driver) {
    throw std::logic_error("Raft owner still running");
  }
  if (voter.generation == UINT64_MAX) {
    throw std::overflow_error("Raft voter generation exhausted");
  }

  ++voter.generation;
  if (voter.published) {
    restore_ = Restore{{group_, peer, voter.generation, Restore::Phase::kValidate}, voter.published};
    return;
  }
  Open(peer);
}

bool Schedule::Finish(Restore::Ticket ticket) {
  if (!restore_ || restore_->ticket != ticket) {
    return false;
  }

  // The same cut can be loaded again after a crash. Both the opening
  // generation and the phase distinguish the two completions.
  if (ticket.phase == Restore::Phase::kValidate) {
    Open(ticket.peer);
  } else {
    restore_.reset();
  }
  return true;
}

void Schedule::Open(size_t peer) {
  auto& voter = voters.at(peer);
  auto storage = std::make_unique<VolatileStorage>(voter.disk);
  Startup startup;
  if (auto image = voter.published) {
    startup.find_snapshot = [image](std::optional<SnapshotMetadata>& saved) {
      saved = image->metadata;
      return std::error_code{};
    };

    // A crash after publication can leave a matching prefix on disk.
    // Driver::Open checks the suffix before calling prepare. A short or
    // conflicting log has already moved past the cut by then.
    startup.prepare = [log = storage.get(), cut = image->metadata.position.index] {
      return log->FirstIndex() <= cut ? log->CompactPrefix(cut + 1) : std::error_code{};
    };
    startup.load_snapshot = [this](const SnapshotMetadata&) {
      restore_->ticket.phase = Restore::Phase::kActivate;
      return std::error_code{};
    };
  }

  // Keep language callbacks off the driver stack. The caller applies
  // this stream before starting the next event, even after a timeout.
  auto apply = [this, peer](uint64_t index, LogEntry entry) -> std::error_code {
    if (entry.kind == EntryKind::kData) {
      try {
        applied.push_back({peer, {entry.term, index}, std::move(entry.data)});
      } catch (...) {
        return std::make_error_code(std::errc::not_enough_memory);
      }
    }

    return {};
  };

  std::error_code error;
  voter.driver = Driver::Open({.group_id = "simulation", .local_peer = names_[peer], .initial_voters = {names_, {}}},
                              {.seed = elections_(), .send_snapshots = false}, std::move(storage), startup, Now(),
                              std::move(apply), error);
  Check(error);
}

void Schedule::Send(size_t peer) {
  if (restore_ && restore_->ticket.peer == peer) {
    throw std::logic_error("Finish the pending restore before sending requests");
  }

  for (auto& outbound : voters[peer].driver->TakeRequests()) {
    network_.Send({peer, std::move(outbound.token), std::move(outbound.request), std::nullopt});
  }
}

Reply Schedule::Receive(Driver& driver, const Request& request, RequestKind kind) const {
  if (const auto* vote = std::get_if<protocol::VoteRequest>(&request)) {
    protocol::VoteResponse reply;
    Check(driver.ReceiveVote(Now(), *vote, kind == RequestKind::kPreVote, reply));
    return reply;
  }

  const auto& append = std::get<protocol::AppendRequest>(request);
  std::vector<LogEntryView> entries;
  entries.reserve(append.entries.size());
  for (const auto& entry : append.entries) {
    entries.push_back({entry.term, entry.kind, entry.data, entry.voters.peers, entry.voters.old_peers});
  }

  protocol::AppendResponse reply;
  Check(driver.ReceiveAppend(Now(), append.header, entries, reply));
  return reply;
}

void Schedule::Deliver(Flight flight) {
  if (flight.request) {
    const auto peer = std::ranges::find(names_, flight.token.peer);
    const auto target = static_cast<size_t>(peer - names_.begin());
    if (auto& driver = voters.at(target).driver) {
      flight.reply = Receive(*driver, *flight.request, flight.token.kind);
      Send(target);
    }

    // Give the reply its own delay. An offline voter causes a transport
    // failure at the sender, which frees the outstanding request.
    flight.request.reset();
    network_.Send(std::move(flight));
    return;
  }

  if (auto& driver = voters[flight.sender].driver) {
    Check(driver->Complete(Now(), flight.token, flight.reply ? &*flight.reply : nullptr));
    Send(flight.sender);
  }
}

void Schedule::Advance(TimeMs end) {
  auto next = end;
  for (const auto& voter : voters) {
    if (voter.driver) {
      next = std::min(next, voter.driver->NextDeadline().value_or(end));
    }
  }

  // Stop at the first packet or timer. Break ties by voter number,
  // then deliver packets in send order, as in earlier single-group runs.
  network_.Advance(next);
  for (size_t peer = 0; peer < voters.size(); ++peer) {
    if (auto& driver = voters[peer].driver; driver && driver->NextDeadline().value_or(UINT64_MAX) <= Now()) {
      Check(driver->Tick(Now()));
      Send(peer);
    }
  }

  while (network_.Ready()) {
    Deliver(network_.Take());
  }
}

}  // namespace quorumkit::raft::simulation
