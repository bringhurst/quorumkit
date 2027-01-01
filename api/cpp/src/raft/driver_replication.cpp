#include <algorithm>
#include <new>
#include <utility>

#include "driver_internal.hpp"
#include "quorumkit/raft/driver.hpp"

namespace quorumkit::raft {
namespace {

std::vector<LogEntryView> EntryViews(std::span<const LogEntry> entries) {
  std::vector<LogEntryView> views;
  views.reserve(entries.size());
  for (const auto& entry : entries) {
    views.push_back({entry.term, entry.kind, entry.data, entry.voters.peers, entry.voters.old_peers});
  }

  return views;
}

bool WithinAppendLimits(std::span<const LogEntryView> entries, const DriverOptions& options) {
  if (entries.size() > options.max_entries_per_append) {
    return false;
  }

  detail::ReplicaState::AppendLimits limits{.entries = options.max_entries_per_append,
                                            .bytes = options.max_bytes_per_append,
                                            .voters = options.max_voters_per_append};
  for (const auto& entry : entries) {
    if (!limits.TakePayload(entry)) {
      return false;
    }
  }

  return true;
}

}  // namespace

std::error_code Driver::Submit(TimeMs now, uint64_t expected_term, std::string_view payload, LogPosition& position,
                               const Appended& appended) {
  const Proposal proposal{expected_term, payload};
  return SubmitBatch(now, {&proposal, 1}, position, appended);
}

std::error_code Driver::SubmitBatch(TimeMs now, std::span<const Proposal> proposals, LogPosition& last,
                                    const Appended& appended) {
  return AppendProposals(now, EntryKind::kData, proposals, last, appended);
}

std::error_code Driver::AppendProposals(TimeMs now, EntryKind kind, std::span<const Proposal> proposals,
                                        LogPosition& last, const Appended& appended) {
  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  if (proposals.empty()) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (proposals.size() > options_.max_entries_per_append) {
    return std::make_error_code(std::errc::message_size);
  }

  // A queued write may belong to an earlier term even if the front of
  // the queue is current. Check every caller before assigning any index.
  auto remaining = options_.max_bytes_per_append;
  for (const auto& proposal : proposals) {
    if (auto ec = CheckLeader(proposal.expected_term, before)) {
      return ec;
    }

    if (proposal.payload.size() > remaining) {
      return std::make_error_code(std::errc::message_size);
    }

    remaining -= proposal.payload.size();
  }

  // A single write or read barrier needs no vector of entry views.
  std::error_code ec;
  if (proposals.size() == 1) {
    ec = replica_->AppendLocal(kind, proposals.front().payload, last);
  } else {
    std::vector<LogEntryView> entries;
    entries.reserve(proposals.size());
    for (const auto& proposal : proposals) {
      entries.push_back({.term = before.hard_state.term, .kind = kind, .data = proposal.payload});
    }

    ec = replica_->AppendLocal(entries, last);
  }

  // A single voter can apply the entire batch in EndEvent. Register all
  // local positions before the first application callback runs.
  if (!ec && appended) {
    for (uint64_t i = 1; i <= proposals.size(); ++i) {
      appended({.term = before.hard_state.term, .index = before.last_log.index + i});
    }
  }

  if (auto result = EndEvent(before, ec)) {
    return result;
  }

  return QueueAppends();
}

std::error_code Driver::QueueSnapshot(std::string_view peer, detail::OfferCredit credit) {
  protocol::SnapshotRequest request;
  uint64_t id;
  if (auto error = replica_->BuildSnapshot(peer, request, id)) {
    return error;
  }

  outgoing_.push_back({.token = {.peer = std::string(peer),
                                 .kind = RequestKind::kSnapshot,
                                 .term = request.term,
                                 .id = id,
                                 .queued_at = now_,
                                 .offer_credit = std::move(credit)},
                       .request = std::move(request)});
  return {};
}

std::error_code Driver::OfferSnapshots(std::span<std::string_view> waiting) {
  if (waiting.empty()) {
    return {};
  }

  const auto limit = *options_.max_snapshot_flights;
  const auto busy = replica_->SnapshotFlights();
  if (busy >= limit) {
    return {};
  }

  // ReplicationPeers visits names in order. Start after the last offer
  // even if it failed or its peer left. An offline first peer must not
  // consume every chance to catch up. Only an admitted offer gets a ticket.
  std::ranges::rotate(waiting, std::ranges::upper_bound(waiting, last_snapshot_peer_));
  for (const auto peer : waiting.first(std::min(waiting.size(), limit - busy))) {
    // Leave the first waiting destination in place until the packet
    // fits. The next heartbeat retries. Ordinary appends are ready now.
    detail::OfferCredit credit;
    if (snapshot_credit_ && !snapshot_credit_(peer, now_, credit)) break;
    if (auto ec = QueueSnapshot(peer, std::move(credit))) {
      return ec;
    }
    last_snapshot_peer_ = peer;
  }
  return {};
}

std::error_code Driver::QueueAppends() {
  heartbeat_deadline_ = detail::After(now_, options_.heartbeat_ms);
  const auto peers = replica_->ReplicationPeers();
  std::erase_if(last_contact_,
                [&](const auto& contact) { return !std::binary_search(peers.begin(), peers.end(), contact.first); });

  // Discard the shared batch before another event can replace the suffix
  // or move the snapshot. Each outgoing packet keeps its own reference.
  detail::ReplicaState::SharedAppend shared;
  std::vector<std::string_view> waiting;
  const auto lease_send_time = options_.leader_lease_ms != 0 ? std::optional{now_} : std::nullopt;
  for (const auto& peer : peers) {
    detail::ReplicaState::AppendBatch batch;
    const auto ec = replica_->BuildAppend(peer,
                                          {.entries = options_.max_entries_per_append,
                                           .bytes = options_.max_bytes_per_append,
                                           .voters = options_.max_voters_per_append,
                                           .target_bytes = options_.append_bytes_target,
                                           .flights = options_.max_append_flights,
                                           .pending_entries = options_.max_pending_append_entries},
                                          batch, lease_send_time, peers.size() > 1 ? &shared : nullptr);
    if (ec == std::errc::operation_in_progress) {
      continue;
    }

    if (ec == std::errc::result_out_of_range) {
      if (!options_.send_snapshots) {
        continue;
      }

      if (options_.max_snapshot_flights) {
        waiting.emplace_back(peer);
      } else if (auto error = QueueSnapshot(peer)) {
        return error;
      }
      continue;
    }

    if (ec) {
      Status status;
      if (replica_->GetStatus(status)) {
        stop_error_ = ec;
        outgoing_.clear();
      }
      return ec;
    }

    outgoing_.push_back({.token = {.peer = peer,
                                   .kind = RequestKind::kAppend,
                                   .term = batch.request.header.term,
                                   .id = batch.id,
                                   .queued_at = now_},
                         .request = std::move(batch.request)});
  }

  return OfferSnapshots(waiting);
}

std::error_code Driver::ReceiveAppend(TimeMs now, const protocol::AppendHeader& header,
                                      std::span<const LogEntryView> entries, protocol::AppendResponse& reply) {
  if (!WithinAppendLimits(entries, options_)) {
    return std::make_error_code(std::errc::message_size);
  }

  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  protocol::AppendResponse response;
  bool contact = false;
  const auto result = replica_->ReceiveAppend(header, entries, response, contact);
  if (contact) {
    vote_wait_started_ = now;
  }

  if (auto ec = EndEvent(before, result, contact)) {
    return ec;
  }

  reply = response;
  return {};
}

AppendWrite::Completion::Completion(std::shared_ptr<const Ticket> ticket, std::error_code error)
    : ticket_(std::move(ticket)), error_(error) {}

AppendWrite::Completion AppendWrite::Run() && {
  auto run = std::exchange(run_, {});
  if (!run) {
    return {std::exchange(ticket_, {}), std::make_error_code(std::errc::invalid_argument)};
  }

  std::error_code ec;
  try {
    ec = run();
  } catch (const std::bad_alloc&) {
    ec = std::make_error_code(std::errc::not_enough_memory);
  }

  return {std::exchange(ticket_, {}), ec};
}

AppendWrite::Completion AppendWrite::Cancel() && {
  run_ = {};
  return {std::exchange(ticket_, {}), std::make_error_code(std::errc::operation_canceled)};
}

std::error_code Driver::PrepareAppend(TimeMs now, protocol::AppendRequest request, AppendWrite& write) {
  if (write.ticket_) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  // Check the count before allocating a view for each entry.
  if (request.entries.size() > options_.max_entries_per_append) {
    return std::make_error_code(std::errc::message_size);
  }

  std::vector<LogEntryView> views;
  try {
    views = EntryViews(request.entries.View());
  } catch (const std::bad_alloc&) {
    return std::make_error_code(std::errc::not_enough_memory);
  }

  if (!WithinAppendLimits(views, options_)) {
    return std::make_error_code(std::errc::message_size);
  }

  Status before;
  if (auto ec = BeginEvent(now, before)) {
    return ec;
  }

  std::error_code ec;
  auto plan = replica_->PrepareReceiveAppend(request.header, views, ec);
  if (!plan) {
    return EndEvent(before, ec);
  }

  // The worker can outlive the driver. It owns the entries and holds
  // the store open until the write finishes. The driver keeps the plan.
  AppendWrite job;
  job.ticket_ = std::make_shared<const AppendWrite::Ticket>();
  job.needs_storage_ = plan->writes.vote || plan->writes.skip != request.entries.size();
  job.run_ = [store = replica_->PinStorage(), writes = plan->writes, entries = std::move(request.entries)] {
    return writes.Run(*store, EntryViews(entries.View()));
  };

  pending_append_ =
      std::make_unique<PendingAppend>(PendingAppend{job.ticket_, before, std::move(request.header), std::move(*plan)});
  write = std::move(job);
  return {};
}

std::error_code Driver::CompleteAppend(TimeMs now, const AppendWrite::Completion& completion,
                                       protocol::AppendResponse& reply) {
  if (!pending_append_ || pending_append_->ticket != completion.ticket_ || now < now_) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  auto pending = std::move(pending_append_);
  now_ = now;
  protocol::AppendResponse response;
  bool contact = false;
  const auto result =
      replica_->FinishReceiveAppend(pending->header, std::move(pending->plan), completion.error_, response, contact);
  if (contact) {
    vote_wait_started_ = now;
  }

  if (auto ec = EndEvent(pending->before, result, contact)) {
    return ec;
  }

  reply = response;
  return {};
}

}  // namespace quorumkit::raft
