#include "quorumkit/braft/follower_receiver.hpp"

#include <algorithm>
#include <limits>
#include <utility>

#include "peer_lists.hpp"
#include "quorumkit/braft/append_entries.hpp"
#include "request_vote.pb.h"
#include "storage_meta.pb.h"

namespace quorumkit::braft {
namespace {

namespace wire = compat::wire;

constexpr auto kMaxIndex = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
constexpr auto kMaxTerm = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
constexpr std::size_t kMaxVoteMessageSize = 4096;

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

std::error_code Stopped() { return std::make_error_code(std::errc::state_not_recoverable); }

bool HasVoter(const VoterConfiguration& voters, std::string_view peer) {
  return std::find(voters.peers.begin(), voters.peers.end(), peer) != voters.peers.end() ||
         std::find(voters.old_peers.begin(), voters.old_peers.end(), peer) != voters.old_peers.end();
}

bool ValidVoters(const VoterConfiguration& voters) {
  return !voters.peers.empty() && detail::ValidPeers(voters.peers) && detail::ValidPeers(voters.old_peers);
}

std::error_code CheckPublishedSnapshot(const FollowerOptions& options) {
  std::optional<PublishedSnapshot> snapshot;
  if (auto ec = LoadLatestSnapshot(options.data_directory / "snapshot", snapshot)) {
    return ec;
  }

  const SnapshotManifest recovered{.index = static_cast<int64_t>(options.snapshot.index),
                                   .term = static_cast<int64_t>(options.snapshot.term),
                                   .peers = options.snapshot_voters.peers,
                                   .old_peers = options.snapshot_voters.old_peers,
                                   .files = {}};
  if (!snapshot || !SameSnapshotMetadata(snapshot->manifest, recovered)) {
    return Invalid();
  }

  return {};
}

std::error_code EncodeConfiguration(const AppendEntry& entry, std::string& payload) {
  wire::ConfigurationMeta configuration;
  for (const auto& peer : entry.peers) {
    configuration.add_peers(peer);
  }

  for (const auto& peer : entry.old_peers) {
    configuration.add_old_peers(peer);
  }

  if (!configuration.SerializeToString(&payload)) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  return {};
}

}  // namespace

FollowerReceiver::FollowerReceiver(FollowerOptions options, HardState durable, Replica replica,
                                   std::unique_ptr<SegmentLog> log)
    : options_(std::move(options)),
      durable_(std::move(durable)),
      replica_(std::move(replica)),
      log_(std::move(log)),
      configuration_index_(options_.snapshot.index),
      committed_(options_.snapshot.index) {
  if (durable_.voted_for) {
    peer_ids_.push_back(*durable_.voted_for);
  }
}

std::unique_ptr<FollowerReceiver> FollowerReceiver::Open(FollowerOptions options, std::error_code& ec) {
  const auto snapshot = options.snapshot;
  const bool empty_config = options.snapshot_voters.peers.empty() && options.snapshot_voters.old_peers.empty();
  if (!detail::ValidId(options.group_id) || !detail::ValidId(options.local_peer) || snapshot.index >= kMaxIndex ||
      (snapshot.index == 0) != (snapshot.term == 0) ||
      (!ValidVoters(options.snapshot_voters) && !(snapshot.index == 0 && empty_config))) {
    ec = Invalid();
    return nullptr;
  }

  auto log = SegmentLog::Open(options.data_directory / "log", options.log_options, ec);
  if (!log) {
    return nullptr;
  }

  HardState durable;
  ec = LoadHardState(options.data_directory / "raft_meta", durable);
  if (ec) {
    return nullptr;
  }

  const auto base = static_cast<int64_t>(snapshot.index);
  const auto base_term = log->Term(base);
  if (log->FirstIndex() > base + 1 || snapshot.term > static_cast<uint64_t>(durable.term)) {
    ec = Invalid();
    return nullptr;
  }

  if (base_term && static_cast<uint64_t>(*base_term) != snapshot.term) {
    // A crash after publication can leave the old conflicting suffix on disk.
    // Only discard it when the caller opened the durable snapshot.
    ec = CheckPublishedSnapshot(options);
    if (ec) {
      return nullptr;
    }

    ec = log->ReplaceSuffix(log->FirstIndex() - 1, {});
    if (ec) {
      return nullptr;
    }
  }

  if (log->LastIndex() < base) {
    ec = log->CompactPrefix(base + 1);
    if (ec) {
      return nullptr;
    }
  }

  auto last = snapshot;
  if (log->LastIndex() > base) {
    last.index = static_cast<uint64_t>(log->LastIndex());
    last.term = static_cast<uint64_t>(log->Term(log->LastIndex()).value_or(0));
    if (last.term < snapshot.term || last.term == 0 || last.term > static_cast<uint64_t>(durable.term)) {
      ec = Invalid();
      return nullptr;
    }
  }

  // A recovered vote takes slot zero even if that peer left the configuration.
  auto replica = Replica::Create(
      {.term = static_cast<uint64_t>(durable.term), .voted_for = 0, .has_vote = durable.voted_for.has_value()}, last);
  if (!replica) {
    ec = std::make_error_code(std::errc::io_error);
    return nullptr;
  }

  auto receiver = std::unique_ptr<FollowerReceiver>{
      new FollowerReceiver(std::move(options), std::move(durable), std::move(*replica), std::move(log))};
  receiver->terms_.reserve(last.index - snapshot.index);
  uint64_t preceding = snapshot.term;
  for (uint64_t index = snapshot.index + 1; index <= last.index; ++index) {
    const auto term = receiver->log_->Term(static_cast<int64_t>(index));
    if (!term || static_cast<uint64_t>(*term) < preceding) {
      ec = std::make_error_code(std::errc::illegal_byte_sequence);
      return nullptr;
    }

    preceding = static_cast<uint64_t>(*term);
    receiver->terms_.push_back(preceding);
  }

  ec = receiver->RecoverVoters();
  if (ec) {
    return nullptr;
  }

  return receiver;
}

std::error_code FollowerReceiver::RecoverVoters() {
  return ReadVotersThrough(static_cast<uint64_t>(log_->LastIndex()), voters_, configuration_index_);
}

std::error_code FollowerReceiver::ReadVotersThrough(uint64_t last, VoterConfiguration& voters,
                                                    uint64_t& configuration_index) const {
  for (int64_t index = static_cast<int64_t>(last); index > static_cast<int64_t>(options_.snapshot.index); --index) {
    if (log_->Type(index) != EntryType::kConfiguration) {
      continue;
    }

    StoredLogRecord row;
    if (auto ec = log_->Read(index, row)) {
      return ec;
    }

    wire::ConfigurationMeta configuration;
    if (!configuration.ParseFromString(row.payload)) {
      return std::make_error_code(std::errc::illegal_byte_sequence);
    }

    VoterConfiguration recovered{.peers = {configuration.peers().begin(), configuration.peers().end()},
                                 .old_peers = {configuration.old_peers().begin(), configuration.old_peers().end()}};
    if (!ValidVoters(recovered)) {
      return std::make_error_code(std::errc::illegal_byte_sequence);
    }

    voters = std::move(recovered);
    configuration_index = static_cast<uint64_t>(index);
    return {};
  }

  voters = options_.snapshot_voters;
  configuration_index = options_.snapshot.index;
  return {};
}

uint64_t FollowerReceiver::PeerNumber(std::string_view peer) {
  const auto it = std::find(peer_ids_.begin(), peer_ids_.end(), peer);
  const auto id = static_cast<uint64_t>(it - peer_ids_.begin());
  if (it == peer_ids_.end()) {
    peer_ids_.emplace_back(peer);
  }

  return id;
}

std::error_code FollowerReceiver::Persist(quorumkit::HardState state) {
  HardState next{.term = static_cast<int64_t>(state.term), .voted_for = std::nullopt};
  if (state.has_vote) {
    next.voted_for = peer_ids_.at(state.voted_for);
  }

  if (next.term != durable_.term || next.voted_for != durable_.voted_for) {
    if (auto ec = SaveHardState(options_.data_directory / "raft_meta", next)) {
      return ec;
    }

    durable_ = std::move(next);
  }

  return {};
}

std::error_code FollowerReceiver::PreVote(std::string_view request, std::string& response) {
  return Vote(request, response, true, nullptr);
}

std::error_code FollowerReceiver::RequestVote(std::string_view request, std::string& response, bool* granted) {
  return Vote(request, response, false, granted);
}

std::error_code FollowerReceiver::Vote(std::string_view request, std::string& response, bool pre_vote,
                                       bool* vote_granted) {
  if (failed_) {
    return Stopped();
  }

  wire::RequestVoteRequest message;
  if (request.size() > kMaxVoteMessageSize ||
      !message.ParseFromArray(request.data(), static_cast<int>(request.size())) ||
      message.group_id() != options_.group_id || message.peer_id() != options_.local_peer || message.term() <= 0 ||
      !detail::ValidId(message.server_id()) || message.last_log_term() < 0 ||
      message.last_log_term() > message.term() || message.last_log_index() < 0 ||
      (message.last_log_index() == 0) != (message.last_log_term() == 0)) {
    return Invalid();
  }

  const auto previous_term = durable_.term;
  bool granted = false;
  if (HasVoter(voters_, options_.local_peer) && HasVoter(voters_, message.server_id())) {
    const auto term = static_cast<uint64_t>(message.term());
    const quorumkit::LogPosition last{.term = static_cast<uint64_t>(message.last_log_term()),
                                      .index = static_cast<uint64_t>(message.last_log_index())};
    if (pre_vote) {
      granted = replica_.PreVote(term, last);
    } else {
      const auto candidate = PeerNumber(message.server_id());
      failed_ = true;
      const auto result = replica_.RequestVote({.term = term, .candidate = candidate, .last_log = last});
      if (auto ec = Persist(result.hard_state)) {
        return ec;
      }

      granted = result.granted;
      failed_ = false;
    }
  }

  wire::RequestVoteResponse reply;
  reply.set_term(durable_.term);
  reply.set_granted(granted);
  reply.set_previous_term(previous_term);
  if (!reply.SerializeToString(&response)) {
    return std::make_error_code(std::errc::io_error);
  }

  if (vote_granted) {
    *vote_granted = granted;
  }

  return {};
}

std::error_code FollowerReceiver::AppendEntries(std::string_view request, std::string_view attachment,
                                                std::string& response, bool* leader_contact) {
  if (failed_) {
    return Stopped();
  }

  AppendEntriesRequest message;
  if (auto ec = DecodeAppendEntries(request, attachment, message)) {
    return ec;
  }

  if (message.group_id != options_.group_id || message.peer_id != options_.local_peer ||
      message.server_id == options_.local_peer) {
    return Invalid();
  }

  std::vector<uint64_t> incoming;
  incoming.reserve(message.entries.size());
  for (const auto& entry : message.entries) {
    if (entry.data.size() > options_.log_options.max_entry_bytes) {
      return std::make_error_code(std::errc::message_size);
    }

    incoming.push_back(static_cast<uint64_t>(entry.term));
  }

  const auto previous = static_cast<uint64_t>(message.prev_log_index);
  const auto base_index = std::max(options_.snapshot.index, std::min(committed_, previous));
  const auto cut = static_cast<std::size_t>(base_index - options_.snapshot.index);
  const auto base_term = cut == 0 ? options_.snapshot.term : terms_.at(cut - 1);
  const auto window = std::span<const uint64_t>{terms_}.subspan(cut);
  const auto edit = replica_.AppendEntries(
      {.base = {.term = base_term, .index = base_index}, .terms = window, .committed = committed_},
      {.term = static_cast<uint64_t>(message.term),
       .previous = {.term = static_cast<uint64_t>(message.prev_log_term), .index = previous},
       .terms = incoming,
       .leader_commit = static_cast<uint64_t>(message.committed_index)});
  if (!edit) {
    return Invalid();
  }

  failed_ = true;
  if (auto ec = Persist(edit->hard_state)) {
    return ec;
  }

  if (edit->accepted) {
    if (edit->keep > window.size() || edit->skip > incoming.size() || edit->committed < committed_) {
      return Stopped();
    }

    if (edit->skip < incoming.size()) {
      const auto appended = std::span<const AppendEntry>{message.entries}.subspan(edit->skip);
      const auto keep = base_index + edit->keep;
      bool update_voters = keep < configuration_index_;
      std::vector<std::string> configuration_payloads(appended.size());
      std::vector<LogRecord> records;
      records.reserve(appended.size());
      for (std::size_t i = 0; i < appended.size(); ++i) {
        const auto& entry = appended[i];
        auto data = entry.data;
        if (entry.type == EntryType::kConfiguration) {
          if (auto ec = EncodeConfiguration(entry, configuration_payloads[i])) {
            return ec;
          }

          data = configuration_payloads[i];
          update_voters = true;
        }

        records.push_back({.term = entry.term, .type = entry.type, .payload = data});
      }

      if (auto ec = log_->ReplaceSuffix(static_cast<int64_t>(keep), records)) {
        return ec;
      }

      terms_.resize(cut + edit->keep);
      terms_.insert(terms_.end(), incoming.begin() + edit->skip, incoming.end());
      if (update_voters) {
        if (auto ec = RecoverVoters()) {
          return ec;
        }
      }
    }

    committed_ = edit->committed;
  }

  auto ec = EncodeAppendResponse(
      {.term = durable_.term, .success = edit->accepted, .last_log_index = log_->LastIndex(), .readonly = {}},
      response);
  failed_ = static_cast<bool>(ec);
  if (!ec && message.term == durable_.term) {
    heard_leader_term_ = message.term;
    heard_leader_ = std::move(message.server_id);
  }

  if (!ec && leader_contact) {
    *leader_contact = message.term == durable_.term;
  }

  return ec;
}

std::error_code FollowerReceiver::BeginCampaign(Status& status) { return StartCampaign(std::nullopt, status); }

std::error_code FollowerReceiver::BeginPreCampaign(Status& status) {
  if (pre_vote_round_ == std::numeric_limits<uint64_t>::max()) {
    return std::make_error_code(std::errc::value_too_large);
  }

  return StartCampaign(++pre_vote_round_, status);
}

std::error_code FollowerReceiver::StartCampaign(std::optional<uint64_t> round, Status& status) {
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

  failed_ = true;
  if (auto ec = Persist(next->hard_state)) {
    return ec;
  }

  if (next->role == QUORUMKIT_LEADER) {
    StartReplication(*next);
  }

  failed_ = false;
  status = *next;
  return {};
}

std::error_code FollowerReceiver::GetStatus(Status& status) const {
  if (failed_) {
    return Stopped();
  }

  status = replica_.GetStatus();
  return {};
}

std::error_code FollowerReceiver::MakeVoteRequest(std::string_view peer, VoteCall& call) const {
  return MakeElectionRequest(peer, false, call);
}

std::error_code FollowerReceiver::MakePreVoteRequest(std::string_view peer, VoteCall& call) const {
  return MakeElectionRequest(peer, true, call);
}

std::error_code FollowerReceiver::MakeElectionRequest(std::string_view peer, bool pre_vote, VoteCall& call) const {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  const bool active = pre_vote ? status.pre_vote_term != 0 : status.role == QUORUMKIT_CANDIDATE;
  if (!active || peer == options_.local_peer || !HasVoter(voters_, peer)) {
    return std::make_error_code(std::errc::operation_not_permitted);
  }

  wire::RequestVoteRequest request;
  request.set_group_id(options_.group_id);
  request.set_server_id(options_.local_peer);
  request.set_peer_id(peer.data(), peer.size());
  const auto term = pre_vote ? status.pre_vote_term : status.hard_state.term;
  request.set_term(static_cast<int64_t>(term));
  request.set_last_log_index(static_cast<int64_t>(status.last_log.index));
  request.set_last_log_term(static_cast<int64_t>(status.last_log.term));
  VoteCall next{.term = term, .body = {}, .round = pre_vote ? status.pre_vote_round : 0};
  if (!request.SerializeToString(&next.body)) {
    return std::make_error_code(std::errc::io_error);
  }

  call = std::move(next);
  return {};
}

std::error_code FollowerReceiver::ReceiveVoteReply(std::string_view peer, uint64_t request_term,
                                                   std::string_view response, Status& status) {
  return ReceiveElectionReply(peer, std::nullopt, request_term, response, status);
}

std::error_code FollowerReceiver::ReceivePreVoteReply(std::string_view peer, uint64_t round, uint64_t request_term,
                                                      std::string_view response, Status& status) {
  return ReceiveElectionReply(peer, round, request_term, response, status);
}

std::error_code FollowerReceiver::ReceiveElectionReply(std::string_view peer, std::optional<uint64_t> round,
                                                       uint64_t request_term, std::string_view response,
                                                       Status& status) {
  if (failed_) {
    return Stopped();
  }

  wire::RequestVoteResponse reply;
  if (peer == options_.local_peer || !detail::ValidId(peer) || request_term == 0 || request_term > kMaxTerm ||
      response.size() > kMaxVoteMessageSize ||
      !reply.ParseFromArray(response.data(), static_cast<int>(response.size())) || reply.term() < 0) {
    return Invalid();
  }

  if (!HasVoter(voters_, peer)) {
    return GetStatus(status);
  }

  const auto previous_role = replica_.GetStatus().role;
  const VoteReply vote{.peer = PeerNumber(peer),
                       .request_term = request_term,
                       .term = static_cast<uint64_t>(reply.term()),
                       .granted = reply.granted()};
  const auto next = round ? replica_.ReceivePreVoteReply(*round, vote) : replica_.ReceiveVoteReply(vote);
  failed_ = true;
  if (auto ec = Persist(next.hard_state)) {
    return ec;
  }

  if (previous_role != QUORUMKIT_LEADER && next.role == QUORUMKIT_LEADER) {
    StartReplication(next);
  }

  failed_ = false;
  status = next;
  return {};
}

uint64_t FollowerReceiver::CommitIndex() const { return committed_; }

std::error_code FollowerReceiver::ReadCommitted(int64_t index, StoredLogRecord& record) const {
  if (failed_) {
    return Stopped();
  }

  if (index <= static_cast<int64_t>(options_.snapshot.index) || index > static_cast<int64_t>(committed_)) {
    return Invalid();
  }

  return log_->Read(index, record);
}

const VoterConfiguration& FollowerReceiver::LatestVoters() const { return voters_; }

bool FollowerReceiver::ChangingVoters() const {
  return CatchingUpVoters() || !voters_.old_peers.empty() || configuration_index_ > committed_;
}

bool FollowerReceiver::CatchingUpVoters() const { return catching_up_.has_value(); }

std::optional<std::string> FollowerReceiver::KnownLeader() const {
  Status status;
  if (GetStatus(status)) {
    return {};
  }

  if (status.role == QUORUMKIT_LEADER) {
    return options_.local_peer;
  }

  if (status.role == QUORUMKIT_FOLLOWER && status.pre_vote_term == 0 && heard_leader_term_ == durable_.term &&
      !heard_leader_.empty()) {
    return heard_leader_;
  }

  return {};
}

}  // namespace quorumkit::braft
