#include "replica_state.hpp"

#include <algorithm>
#include <limits>
#include <new>
#include <utility>

#include "peer_ids.hpp"
#include "quorumkit/raft.h"

namespace quorumkit::raft::detail {
namespace {

constexpr auto kMaxIndex = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
constexpr auto kMaxTerm = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

std::error_code Stopped() { return std::make_error_code(std::errc::state_not_recoverable); }

uint64_t RememberPeer(std::vector<std::string>& peers, std::string_view peer) {
  const auto it = std::find(peers.begin(), peers.end(), peer);
  const auto id = static_cast<uint64_t>(it - peers.begin());
  if (it == peers.end()) {
    peers.emplace_back(peer);
  }

  return id;
}

bool HasVoter(const VoterConfiguration& voters, std::string_view peer) {
  return std::find(voters.peers.begin(), voters.peers.end(), peer) != voters.peers.end() ||
         std::find(voters.old_peers.begin(), voters.old_peers.end(), peer) != voters.old_peers.end();
}

bool ValidVoters(const VoterConfiguration& voters) {
  return !voters.peers.empty() && ValidPeers(voters.peers) && ValidPeers(voters.old_peers);
}

}  // namespace

ReplicaState::ReplicaState(ReplicaOptions options, TermVote durable, Replica replica, std::unique_ptr<Storage> storage,
                           std::vector<std::string> peer_ids)
    : options_(std::move(options)),
      durable_(std::move(durable)),
      replica_(std::move(replica)),
      storage_(std::move(storage)),
      peer_ids_(std::move(peer_ids)),
      configuration_index_(options_.snapshot.index),
      committed_(options_.snapshot.index) {}

std::unique_ptr<ReplicaState> ReplicaState::Open(ReplicaOptions options, std::unique_ptr<Storage> storage,
                                                 const VerifySnapshot& verify, std::error_code& ec) {
  const auto snapshot = options.snapshot;
  const bool empty_config = options.snapshot_voters.peers.empty() && options.snapshot_voters.old_peers.empty();
  if (!storage || !ValidId(options.group_id) || !ValidId(options.local_peer) ||
      (!ValidVoters(options.snapshot_voters) && !(snapshot.index == 0 && empty_config))) {
    ec = Invalid();
    return nullptr;
  }

  auto recovered = RecoverLog(*storage, snapshot, verify, ec);
  if (!recovered) {
    return nullptr;
  }

  if (recovered->last_log.index > kMaxIndex || recovered->term_vote.term > kMaxTerm ||
      (recovered->term_vote.voted_for && !ValidId(*recovered->term_vote.voted_for))) {
    ec = Invalid();
    return nullptr;
  }

  std::vector<std::string> peer_ids{options.local_peer};
  HardState hard{.term = recovered->term_vote.term, .voted_for = 0, .has_vote = false};
  if (const auto& vote = recovered->term_vote.voted_for) {
    // A peer that has left the configuration still holds its vote in this term.
    hard.voted_for = RememberPeer(peer_ids, *vote);
    hard.has_vote = true;
  }

  auto replica = Replica::Create(hard, recovered->last_log);
  if (!replica) {
    ec = std::make_error_code(std::errc::io_error);
    return nullptr;
  }

  auto receiver =
      std::unique_ptr<ReplicaState>{new ReplicaState(std::move(options), std::move(recovered->term_vote),
                                                     std::move(*replica), std::move(storage), std::move(peer_ids))};
  receiver->terms_ = std::move(recovered->log_terms);
  receiver->recovered_through_ = recovered->last_log.index;

  ec = receiver->RecoverVoters();
  if (ec) {
    return nullptr;
  }

  return receiver;
}

std::error_code ReplicaState::RecoverVoters() {
  return ReadVotersThrough(storage_->LastIndex(), voters_, configuration_index_);
}

std::error_code ReplicaState::ReadVotersThrough(uint64_t last, VoterConfiguration& voters,
                                                uint64_t& configuration_index) const {
  for (uint64_t index = last; index > options_.snapshot.index; --index) {
    const auto kind = storage_->Kind(index);
    if (!kind) {
      return std::make_error_code(std::errc::illegal_byte_sequence);
    }

    if (*kind != EntryKind::kConfiguration) {
      continue;
    }

    LogEntry entry;
    if (auto ec = storage_->Read(index, entry)) {
      return ec;
    }

    if (!ValidVoters(entry.voters)) {
      return std::make_error_code(std::errc::illegal_byte_sequence);
    }

    voters = std::move(entry.voters);
    configuration_index = index;
    return {};
  }

  voters = options_.snapshot_voters;
  configuration_index = options_.snapshot.index;
  return {};
}

uint64_t ReplicaState::PeerNumber(std::string_view peer) { return RememberPeer(peer_ids_, peer); }

std::optional<TermVote> ReplicaState::NextTermVote(quorumkit::raft::HardState state) const {
  TermVote next{.term = state.term, .voted_for = std::nullopt};
  if (state.has_vote) {
    next.voted_for = peer_ids_.at(state.voted_for);
  }

  if (next.term == durable_.term && next.voted_for == durable_.voted_for) {
    return std::nullopt;
  }

  return next;
}

std::error_code ReplicaState::Persist(quorumkit::raft::HardState state) {
  if (auto next = NextTermVote(state)) {
    if (auto ec = storage_->SaveTermVote(*next)) {
      return ec;
    }

    durable_ = std::move(*next);
  }

  return {};
}

std::error_code ReplicaState::Vote(const protocol::VoteRequest& request, protocol::VoteResponse& response,
                                   bool pre_vote, bool hold_vote) {
  if (failed_) {
    return Stopped();
  }

  if (request.route.group != options_.group_id || request.route.to != options_.local_peer ||
      !ValidId(request.route.from) || request.term == 0 || request.term > kMaxTerm ||
      request.last_log.term > request.term || request.last_log.index > kMaxIndex ||
      (request.last_log.index == 0) != (request.last_log.term == 0)) {
    return Invalid();
  }

  const auto previous_term = durable_.term;
  bool granted = false;
  std::optional<bool> rejected_by_lease;
  if (HasVoter(voters_, options_.local_peer) && HasVoter(voters_, request.route.from)) {
    if (hold_vote) {
      rejected_by_lease = replica_.PreVote(request.term, request.last_log);
    } else if (pre_vote) {
      granted = replica_.PreVote(request.term, request.last_log);
    } else {
      const auto candidate = PeerNumber(request.route.from);

      // RequestVote changes the in-memory vote. A failed sync can leave
      // either vote on disk. Only recovery can tell us which one to honor.
      failed_ = true;
      const auto result =
          replica_.RequestVote({.term = request.term, .candidate = candidate, .last_log = request.last_log});

      if (auto ec = Persist(result.hard_state)) {
        return ec;
      }

      if (durable_.term > previous_term) {
        StopReplication();
      }

      granted = result.granted;
      failed_ = false;
    }
  }

  response = {.term = durable_.term,
              .granted = granted,
              .previous_term = previous_term,
              .rejected_by_lease = rejected_by_lease};
  return {};
}

std::optional<ReplicaState::PreparedAppend> ReplicaState::PrepareReceiveAppend(const protocol::AppendHeader& header,
                                                                               std::span<const LogEntryView> entries,
                                                                               std::error_code& ec) try {
  if (failed_) {
    ec = Stopped();
    return std::nullopt;
  }

  ec = Invalid();

  if (header.route.group != options_.group_id || header.route.to != options_.local_peer ||
      header.route.from == options_.local_peer || !ValidId(header.route.from) || header.term == 0 ||
      header.term > kMaxTerm || header.previous.term > header.term || header.previous.index > kMaxIndex ||
      entries.size() > kMaxIndex - header.previous.index || header.leader_commit > kMaxIndex ||
      (header.previous.index == 0) != (header.previous.term == 0)) {
    return std::nullopt;
  }

  std::vector<uint64_t> incoming;
  incoming.reserve(entries.size());
  auto previous_term = header.previous.term;
  for (const auto& entry : entries) {
    if (entry.term == 0 || entry.term < previous_term || entry.term > header.term) {
      return std::nullopt;
    }

    switch (entry.kind) {
      case EntryKind::kConfiguration:
        if (!entry.data.empty() || entry.voters.empty() || !ValidPeers(entry.voters) || !ValidPeers(entry.old_voters)) {
          return std::nullopt;
        }
        break;
      case EntryKind::kNoOp:
      case EntryKind::kData:
        if (!entry.voters.empty() || !entry.old_voters.empty() ||
            (entry.kind == EntryKind::kNoOp && !entry.data.empty())) {
          return std::nullopt;
        }
        break;
      default:
        return std::nullopt;
    }

    if (auto invalid = storage_->Validate(entry)) {
      ec = invalid;
      return std::nullopt;
    }

    previous_term = entry.term;
    incoming.push_back(entry.term);
  }

  const auto base_index = std::max(options_.snapshot.index, std::min(committed_, header.previous.index));
  const auto cut = static_cast<std::size_t>(base_index - options_.snapshot.index);
  const auto base_term = cut == 0 ? options_.snapshot.term : terms_.at(cut - 1);
  const auto window = std::span<const uint64_t>{terms_}.subspan(cut);
  AppendResult edit;
  auto next = replica_.PrepareAppend(
      {.base = {.term = base_term, .index = base_index}, .terms = window, .committed = committed_},
      {.term = header.term, .previous = header.previous, .terms = incoming, .leader_commit = header.leader_commit},
      edit);
  if (!next) {
    return std::nullopt;
  }

  if (edit.accepted && (edit.keep > window.size() || edit.skip > incoming.size() || edit.committed < committed_)) {
    failed_ = true;
    ec = Stopped();
    return std::nullopt;
  }

  const auto keep = base_index + edit.keep;
  const auto skip = edit.accepted ? edit.skip : entries.size();
  const auto appended = entries.subspan(skip);
  const bool update_voters =
      !appended.empty() && (keep < configuration_index_ || std::ranges::find(appended, EntryKind::kConfiguration,
                                                                             &LogEntryView::kind) != appended.end());
  incoming.erase(incoming.begin(), incoming.begin() + skip);

  ec.clear();
  return PreparedAppend{.next = std::move(*next),
                        .writes = {.vote = NextTermVote(edit.hard_state), .keep = keep, .skip = skip},
                        .commit = edit.accepted ? std::optional{edit.committed} : std::nullopt,
                        .suffix_terms = std::move(incoming),
                        .keep_terms = cut + edit.keep,
                        .recover_voters = update_voters,
                        .heartbeat = entries.empty()};
} catch (const std::bad_alloc&) {
  ec = std::make_error_code(std::errc::not_enough_memory);
  return std::nullopt;
}

std::error_code ReplicaState::AppendWrites::Run(Storage& storage, std::span<const LogEntryView> entries) const {
  // Recovery must never find entries from a term that did not reach disk.
  if (vote) {
    if (auto ec = storage.SaveTermVote(*vote)) {
      return ec;
    }
  }

  return skip == entries.size() ? std::error_code{} : storage.ReplaceSuffix(keep, entries.subspan(skip));
}

std::error_code ReplicaState::FinishReceiveAppend(const protocol::AppendHeader& header, PreparedAppend plan,
                                                  std::error_code written, protocol::AppendResponse& response,
                                                  bool& leader_contact) {
  failed_ = true;
  if (written) {
    return written;
  }

  if (!plan.suffix_terms.empty()) {
    // A replacement can reuse the same index. Only the prefix kept by
    // the completed disk write can still come from the opening log.
    recovered_through_ = std::min(recovered_through_, plan.writes.keep);
    terms_.resize(plan.keep_terms);
    terms_.insert(terms_.end(), plan.suffix_terms.begin(), plan.suffix_terms.end());
    if (plan.recover_voters) {
      if (auto ec = RecoverVoters()) {
        return ec;
      }
    }
  }

  replica_ = std::move(plan.next);
  if (plan.writes.vote) {
    durable_ = std::move(*plan.writes.vote);
  }

  if (plan.commit) {
    committed_ = *plan.commit;
  }

  leader_contact = header.term == durable_.term;
  if (leader_contact) {
    StopReplication();
    heard_leader_term_ = header.term;
    heard_leader_ = header.route.from;
  }

  const auto last = storage_->LastIndex();
  response = {.term = durable_.term, .success = plan.commit.has_value(), .last_index = last};
  if (response.success && plan.heartbeat) {
    response.read_only = local_read_only_;
  } else if (!response.success && leader_contact && header.previous.index < options_.snapshot.index) {
    response.conflict_start = options_.snapshot;
  } else if (!response.success && leader_contact && header.previous.index != 0 && header.previous.index <= last) {
    const auto offset = static_cast<std::size_t>(header.previous.index - options_.snapshot.index);
    const auto term = offset == 0 ? options_.snapshot.term : terms_.at(offset - 1);
    if (term != header.previous.term) {
      // The snapshot is the earliest entry we can name after compaction.
      const auto first = term == options_.snapshot.term
                             ? options_.snapshot.index
                             : options_.snapshot.index + 1 +
                                   static_cast<uint64_t>(std::ranges::lower_bound(terms_, term) - terms_.begin());
      response.conflict_start = LogPosition{.term = term, .index = first};
    }
  }

  failed_ = false;
  return {};
}

std::error_code ReplicaState::ReceiveAppend(const protocol::AppendHeader& header, std::span<const LogEntryView> entries,
                                            protocol::AppendResponse& response, bool& leader_contact) {
  std::error_code ec;
  auto plan = PrepareReceiveAppend(header, entries, ec);
  if (!plan) {
    return ec;
  }

  failed_ = true;
  ec = plan->writes.Run(*storage_, entries);
  return FinishReceiveAppend(header, std::move(*plan), ec, response, leader_contact);
}

std::error_code ReplicaState::ReceiveTransfer(const protocol::TransferRequest& request,
                                              protocol::TransferResponse& response, bool hold_vote) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (request.route.group != options_.group_id || request.route.to != options_.local_peer ||
      request.route.from == options_.local_peer || !ValidId(request.route.from) || request.term == 0 ||
      request.term > kMaxTerm) {
    return Invalid();
  }

  bool accepted = false;
  if (request.term > durable_.term) {
    if (auto ec = ObserveHigherTerm(request.term)) {
      return ec;
    }
  } else if (!hold_vote && request.term == durable_.term && status.role == QUORUMKIT_RAFT_FOLLOWER &&
             heard_leader_term_ == request.term && heard_leader_ == request.route.from && durable_.term < kMaxTerm &&
             HasVoter(voters_, options_.local_peer)) {
    if (auto ec = BeginCampaign(status)) {
      return ec;
    }

    accepted = true;
  }

  response = {.term = durable_.term, .accepted = accepted};
  return {};
}

std::error_code ReplicaState::BeginCampaign(Status& status) { return StartCampaign(std::nullopt, status); }

std::error_code ReplicaState::BeginPreCampaign(Status& status) {
  if (pre_vote_round_ == std::numeric_limits<uint64_t>::max()) {
    return std::make_error_code(std::errc::value_too_large);
  }

  return StartCampaign(++pre_vote_round_, status);
}

std::error_code ReplicaState::StartCampaign(std::optional<uint64_t> round, Status& status) {
  if (failed_) {
    return Stopped();
  }

  const auto number = [this](const std::string& peer) { return PeerNumber(peer); };
  std::vector<uint64_t> voters(voters_.peers.size()), old_voters(voters_.old_peers.size());
  std::transform(voters_.peers.begin(), voters_.peers.end(), voters.begin(), number);
  std::transform(voters_.old_peers.begin(), voters_.old_peers.end(), old_voters.begin(), number);

  const ConfigurationView configuration{.voters = voters, .old_voters = old_voters};
  const auto self = PeerNumber(options_.local_peer);
  const auto next = round ? replica_.BeginPreCampaign(configuration, self, kMaxTerm, *round)
                          : replica_.BeginCampaign(configuration, self, kMaxTerm);
  if (!next) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  // A single voter can win here. Its self vote must reach disk before
  // the driver can act as leader or ask another voter for a grant.
  failed_ = true;
  if (auto ec = Persist(next->hard_state)) {
    return ec;
  }

  if (next->role == QUORUMKIT_RAFT_LEADER) {
    StartReplication(*next);
  }

  failed_ = false;
  status = *next;
  return {};
}

std::error_code ReplicaState::SetReadOnly(bool read_only) {
  if (failed_) {
    return Stopped();
  }

  local_read_only_ = read_only;
  return {};
}

std::error_code ReplicaState::GetStatus(Status& status) const {
  if (failed_) {
    return Stopped();
  }

  status = replica_.GetStatus();
  return {};
}

std::error_code ReplicaState::MakeElectionRequest(std::string_view peer, bool pre_vote, protocol::VoteRequest& request,
                                                  uint64_t& round) const {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  const bool active = pre_vote ? status.pre_vote_term != 0 : status.role == QUORUMKIT_RAFT_CANDIDATE;
  if (!active || peer == options_.local_peer || !HasVoter(voters_, peer)) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  request = {.route = {.group = options_.group_id, .from = options_.local_peer, .to = std::string(peer)},
             .term = pre_vote ? status.pre_vote_term : status.hard_state.term,
             .last_log = status.last_log};
  round = pre_vote ? status.pre_vote_round : 0;
  return {};
}

std::error_code ReplicaState::ReceiveElectionReply(std::string_view peer, std::optional<uint64_t> round,
                                                   uint64_t request_term, const protocol::VoteResponse& response,
                                                   Status& status) {
  if (failed_) {
    return Stopped();
  }

  if (peer == options_.local_peer || !ValidId(peer) || request_term == 0 || request_term > kMaxTerm ||
      response.term > kMaxTerm) {
    return Invalid();
  }

  if (!HasVoter(voters_, peer)) {
    return GetStatus(status);
  }

  const auto previous_role = replica_.GetStatus().role;
  const VoteReply vote{
      .peer = PeerNumber(peer), .request_term = request_term, .term = response.term, .granted = response.granted};
  const auto next = round ? replica_.ReceivePreVoteReply(*round, vote) : replica_.ReceiveVoteReply(vote);
  failed_ = true;
  if (auto ec = Persist(next.hard_state)) {
    return ec;
  }

  if (previous_role != next.role) {
    if (next.role == QUORUMKIT_RAFT_LEADER) {
      StartReplication(next);
    } else if (previous_role == QUORUMKIT_RAFT_LEADER) {
      StopReplication();
    }
  }

  failed_ = false;
  status = next;
  return {};
}

uint64_t ReplicaState::CommitIndex() const { return committed_; }

std::error_code ReplicaState::CheckApplied(std::string_view group, LogPosition position, uint64_t applied) const {
  if (failed_) {
    return Stopped();
  }
  if (group != options_.group_id || !position.index || position.index > kMaxIndex || !position.term ||
      position.term > kMaxTerm) {
    return Invalid();
  }

  // An uncommitted suffix may still change. Wait for application before
  // checking its term, even if the local entry already looks different.
  if (position.index > applied) {
    return std::make_error_code(std::errc::resource_unavailable_try_again);
  }

  // The snapshot includes its last entry. Earlier committed entries in
  // this group belong to the same prefix (Raft §5.4). Only the term at
  // the cut and the terms after it survive compaction.
  const auto base = options_.snapshot;
  if (position.index < base.index) {
    return position.term <= base.term ? std::error_code{} : Invalid();
  }

  const auto offset = position.index - base.index;
  const auto term = offset == 0 ? base.term : terms_.at(offset - 1);
  return position.term == term ? std::error_code{} : Invalid();
}

std::error_code ReplicaState::ReadCommitted(uint64_t index, LogEntry& entry) const {
  if (failed_) {
    return Stopped();
  }

  if (index <= options_.snapshot.index || index > committed_) {
    return Invalid();
  }

  return storage_->Read(index, entry);
}

const VoterConfiguration& ReplicaState::LatestVoters() const { return voters_; }

std::error_code ReplicaState::ReadMembership(uint64_t applied, MembershipView& view) const {
  MembershipView result;
  result.group = options_.group_id;
  result.term = durable_.term;
  result.applied = applied;

  // The leader can write the final list as soon as it commits the joint
  // entry. Look behind that write for the voters the host has applied.
  if (configuration_index_ > applied) {
    if (auto ec = ReadVotersThrough(applied, result.voters, result.configuration_index)) {
      return ec;
    }
  } else {
    result.voters = voters_;
    result.configuration_index = configuration_index_;
  }

  if (catching_up_) {
    result.target = catching_up_;
  } else if (PendingConfiguration()) {
    result.target = voters_.peers;
  }

  view = std::move(result);
  return {};
}

bool ReplicaState::PendingConfiguration() const {
  return !quorumkit_raft_configuration_stable(configuration_index_, committed_, !voters_.old_peers.empty());
}

bool ReplicaState::ChangingVoters() const { return CatchingUpVoters() || PendingConfiguration(); }

bool ReplicaState::CatchingUpVoters() const { return catching_up_.has_value(); }

std::optional<std::string> ReplicaState::KnownLeader() const {
  Status status;
  if (GetStatus(status)) {
    return {};
  }

  if (status.role == QUORUMKIT_RAFT_LEADER) {
    return options_.local_peer;
  }

  if (status.role == QUORUMKIT_RAFT_FOLLOWER && status.pre_vote_term == 0 && heard_leader_term_ == durable_.term &&
      !heard_leader_.empty()) {
    return heard_leader_;
  }

  return {};
}

}  // namespace quorumkit::raft::detail
