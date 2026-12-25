#include "schedule.hpp"

#include <algorithm>
#include <utility>

namespace quorumkit::raft::simulation {

// What if A loses power after B saves an order? Run one driver per
// voter. Only the disk survives a crash. Recovery starts the application
// over and delivers committed commands in log order (Raft, section 5.3).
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

bool Voter::Applied(LogPosition position) const {
  if (position.index == 0 || position.index > driver->AppliedIndex()) {
    return false;
  }

  // The simulation keeps the whole log, starting at index one.
  const auto& entry = disk.log.at(position.index - 1);
  return entry.term == position.term && entry.kind == EntryKind::kData;
}

Schedule::Schedule(size_t count, uint64_t seed) : voters(count), elections_(seed), delays_(~seed) {
  for (size_t peer = 0; peer < count; ++peer) {
    names_.push_back(std::to_string(peer));
  }

  for (size_t peer = 0; peer < count; ++peer) {
    Start(peer);
  }
}

void Schedule::Start(size_t peer) {
  auto& voter = voters.at(peer);
  if (++voter.generation == 0) {
    throw std::overflow_error("Raft voter generation exhausted");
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
                              {.seed = elections_(), .send_snapshots = false},
                              std::make_unique<detail::VolatileStorage>(voter.disk), {}, now_, std::move(apply), error);
  Check(error);
}

void Schedule::Enqueue(Flight flight) { network_.emplace(now_ + 1 + delays_() % 14, std::move(flight)); }

void Schedule::Send(size_t peer) {
  for (auto& outbound : voters[peer].driver->TakeRequests()) {
    Enqueue({peer, std::move(outbound.token), std::move(outbound.request), std::nullopt});
  }
}

Reply Schedule::Receive(Driver& driver, const Request& request, RequestKind kind) const {
  if (const auto* vote = std::get_if<protocol::VoteRequest>(&request)) {
    protocol::VoteResponse reply;
    Check(driver.ReceiveVote(now_, *vote, kind == RequestKind::kPreVote, reply));
    return reply;
  }

  const auto& append = std::get<protocol::AppendRequest>(request);
  std::vector<LogEntryView> entries;
  entries.reserve(append.entries.size());
  for (const auto& entry : append.entries) {
    entries.push_back({entry.term, entry.kind, entry.data, entry.voters.peers, entry.voters.old_peers});
  }

  protocol::AppendResponse reply;
  Check(driver.ReceiveAppend(now_, append.header, entries, reply));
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
    Enqueue(std::move(flight));
    return;
  }

  if (auto& driver = voters[flight.sender].driver) {
    Check(driver->Complete(now_, flight.token, flight.reply ? &*flight.reply : nullptr));
    Send(flight.sender);
  }
}

void Schedule::Advance(TimeMs end) {
  auto next = network_.empty() ? end : std::min(end, network_.begin()->first);
  for (const auto& voter : voters) {
    if (voter.driver) {
      next = std::min(next, voter.driver->NextDeadline().value_or(end));
    }
  }

  // Break ties by voter number, then packet send order.
  now_ = next;
  for (size_t peer = 0; peer < voters.size(); ++peer) {
    if (auto& driver = voters[peer].driver; driver && driver->NextDeadline().value_or(UINT64_MAX) <= now_) {
      Check(driver->Tick(now_));
      Send(peer);
    }
  }

  while (!network_.empty() && network_.begin()->first == now_) {
    auto packet = network_.extract(network_.begin());
    Deliver(std::move(packet.mapped()));
  }
}

}  // namespace quorumkit::raft::simulation
