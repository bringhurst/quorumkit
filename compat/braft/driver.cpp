#include "quorumkit/braft/driver.hpp"

#include <algorithm>
#include <utility>

#include "driver_access.hpp"
#include "packets.hpp"
#include "peer_lists.hpp"
#include "storage/segment_storage.hpp"
#include "snapshot_payload.hpp"

namespace quorumkit::braft {
namespace {

using quorumkit::detail::DriverAccess;

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

std::optional<RequestKind> Kind(RpcMethod method) {
  switch (method) {
    case RpcMethod::kPreVote:
      return RequestKind::kPreVote;
    case RpcMethod::kRequestVote:
      return RequestKind::kVote;
    case RpcMethod::kAppendEntries:
      return RequestKind::kAppend;
    case RpcMethod::kInstallSnapshot:
      return RequestKind::kSnapshot;
    case RpcMethod::kTimeoutNow:
      return RequestKind::kTransfer;
    case RpcMethod::kGetFile:
    case RpcMethod::kGetLeader:
    case RpcMethod::kCaptureSnapshot:
    case RpcMethod::kTransferLeader:
    case RpcMethod::kAddPeer:
    case RpcMethod::kRemovePeer:
    case RpcMethod::kChangePeers:
    case RpcMethod::kResetPeer:
      return std::nullopt;
  }

  return std::nullopt;
}

std::error_code EncodeRequest(const quorumkit::OutboundRequest& out, const std::filesystem::path& storage,
                              const StartSnapshotReader& start, SnapshotBackend* backend,
                              std::string_view snapshot_address, OutboundRequest& request) {
  request.token.peer = out.token.peer;
  request.token.term = out.token.term;
  request.token.round = out.token.round;
  request.token.queued_at = out.token.queued_at;
  request.token.origin = out.token.origin;

  if (out.token.kind != RequestKind::kSnapshot) {
    request.token.vote_ticket = out.token.vote_ticket;
    if (out.token.kind == RequestKind::kAppend) {
      request.token.replication_id = out.token.id;
    } else if (out.token.kind == RequestKind::kTransfer) {
      request.token.transfer_id = out.token.id;
    }

    return detail::EncodePacket(out, request.token.method, request.packet);
  }

  SnapshotCall call{.id = out.token.id, .packet = {}, .reader = {}};
  const auto& snapshot = std::get<protocol::SnapshotRequest>(out.request);
  if (backend) {
    SnapshotExport offer;
    if (auto ec = backend->Export(snapshot.snapshot, offer)) {
      return ec;
    }

    if (auto ec = detail::EncodeSnapshotOffer(snapshot, std::move(offer), call, snapshot_address)) {
      return ec;
    }
  } else if (auto ec = detail::EncodeSnapshot(storage, start, snapshot, call, snapshot_address)) {
    return ec;
  }

  request.token.method = RpcMethod::kInstallSnapshot;
  request.token.replication_id = call.id;
  request.token.snapshot_reader = std::move(call.reader);
  request.packet = std::move(call.packet);
  return {};
}

}  // namespace

std::error_code detail::EncodePacket(const quorumkit::OutboundRequest& out, RpcMethod& method, RpcPacket& packet) {
  switch (out.token.kind) {
    case RequestKind::kPreVote:
    case RequestKind::kVote:
      method = out.token.kind == RequestKind::kPreVote ? RpcMethod::kPreVote : RpcMethod::kRequestVote;
      return EncodeVote(std::get<protocol::VoteRequest>(out.request), packet.body);
    case RequestKind::kAppend:
      method = RpcMethod::kAppendEntries;
      return EncodeAppend(std::get<protocol::AppendRequest>(out.request), packet.body, packet.attachment);
    case RequestKind::kTransfer:
      method = RpcMethod::kTimeoutNow;
      return EncodeTransfer(std::get<protocol::TransferRequest>(out.request), packet);
    case RequestKind::kSnapshot:
      return std::make_error_code(std::errc::operation_not_supported);
  }

  return Invalid();
}

std::error_code detail::DecodeReply(RequestKind kind, const RpcPacket& packet, Reply& reply) {
  if (kind != RequestKind::kSnapshot && !packet.attachment.empty()) {
    return std::make_error_code(std::errc::bad_message);
  }

  switch (kind) {
    case RequestKind::kPreVote:
    case RequestKind::kVote:
      return detail::DecodeVoteReply(packet.body, reply.emplace<protocol::VoteResponse>());
    case RequestKind::kAppend:
      return detail::DecodeAppendReply(packet.body, reply.emplace<protocol::AppendResponse>());
    case RequestKind::kSnapshot:
      return detail::DecodeSnapshotReply(packet, reply.emplace<protocol::SnapshotResponse>());
    case RequestKind::kTransfer:
      return detail::DecodeTransferReply(packet, reply.emplace<protocol::TransferResponse>());
  }

  return Invalid();
}

Driver::Driver(std::unique_ptr<quorumkit::Driver> driver, std::filesystem::path snapshot_directory,
               DriverOptions options)
    : driver_(std::move(driver)),
      snapshot_directory_(std::move(snapshot_directory)),
      start_(std::move(options.start_snapshot_reader)),
      append_limits_(options.AppendLimits()),
      snapshot_address_(std::move(options.snapshot_address)),
      authorize_snapshot_source_(std::move(options.authorize_snapshot_source)),
      snapshot_backend_(std::move(options.snapshot_backend)) {}

Driver::~Driver() = default;

std::unique_ptr<Driver> Driver::Open(FollowerOptions replica, DriverOptions options, TimeMs now, Apply apply,
                                     std::error_code& ec, const StartupCallbacks* startup) {
  if (!apply || !options.AppendLimits().Valid() || options.max_bytes_per_append < replica.log_options.max_entry_bytes ||
      !detail::ValidReplica(replica.local_peer) || !detail::ValidPeers(replica.snapshot_voters.peers) ||
      !detail::ValidPeers(replica.snapshot_voters.old_peers)) {
    ec = Invalid();
    return {};
  }

  auto paths = detail::StoragePaths(replica);
  auto* backend = options.snapshot_backend.get();
  if ((paths.snapshot.empty() && (replica.snapshot.index != 0 || replica.snapshot.term != 0 || backend)) ||
      (backend && (!startup || startup->load || options.start_snapshot_reader))) {
    ec = Invalid();
    return {};
  }

  if ((ec = detail::CheckReplicaStoragePaths(replica, paths))) {
    return {};
  }

  auto storage = detail::OpenStorage(paths, replica, ec);
  if (!storage) {
    return {};
  }

  Startup boot;
  std::optional<PublishedSnapshot> latest;
  if (backend) {
    boot.find_snapshot = [backend](auto& snapshot) { return backend->Find(snapshot); };
    boot.load_snapshot = [backend](const auto& snapshot) { return backend->Load(snapshot); };
  } else if (!paths.snapshot.empty() && (startup || replica.snapshot.index != 0 || replica.snapshot.term != 0)) {
    boot.find_snapshot = [&](std::optional<SnapshotMetadata>& snapshot) -> std::error_code {
      if (auto error = detail::LoadRestorableSnapshot(paths.snapshot, latest)) {
        return error;
      }

      if (!latest) {
        return replica.snapshot.index == 0 && replica.snapshot.term == 0 ? std::error_code{} : Invalid();
      }

      snapshot = detail::ToMetadata(latest->manifest);
      if (!startup &&
          (snapshot->position.index != replica.snapshot.index || snapshot->position.term != replica.snapshot.term ||
           !std::ranges::is_permutation(snapshot->voters.peers, replica.snapshot_voters.peers) ||
           !std::ranges::is_permutation(snapshot->voters.old_peers, replica.snapshot_voters.old_peers))) {
        return Invalid();
      }

      return {};
    };
  }

  if (startup) {
    boot.prepare = startup->prepare;
    boot.following_changed = startup->following_changed;
    if (startup->load) {
      boot.load_snapshot = [&](const SnapshotMetadata&) { return startup->load(latest->directory, latest->manifest); };
    }
  } else {
    boot.load_snapshot = [](const SnapshotMetadata&) { return std::error_code{}; };
  }

  const quorumkit::DriverOptions timing{
      .election_timeout_ms = options.election_timeout_ms,
      .election_jitter_ms = options.election_jitter_ms,
      .heartbeat_ms = options.heartbeat_ms,
      .seed = options.seed,
      .max_entries_per_append = options.max_entries_per_append,
      .max_bytes_per_append = options.max_bytes_per_append,
      .append_bytes_target = options.append_bytes_target,
      .voter_catchup_timeout_ms = options.voter_catchup_timeout_ms,
      .renew_voter_catchup = options.renew_voter_catchup,
      .voter_catchup_margin = options.voter_catchup_margin,
      .send_snapshots = !paths.snapshot.empty() && (backend || options.start_snapshot_reader),
      .voter_holdoff_ms = options.voter_holdoff_ms,
      .leader_lease_ms = options.leader_lease_ms,
      .max_append_flights = options.max_append_flights,
      .max_pending_append_entries = options.max_pending_append_entries,
      .max_voters_per_append = options.max_voters_per_append};

  auto driver = quorumkit::Driver::Open(
      {.group_id = std::move(replica.group_id),
       .local_peer = std::move(replica.local_peer),
       .initial_voters = replica.snapshot_voters},
      timing, std::move(storage), boot, now,
      [apply = std::move(apply)](uint64_t index, LogEntry entry) {
        StoredLogRecord record;
        if (auto error = detail::ToStoredRecord(std::move(entry), record)) {
          return error;
        }

        return apply(index, record);
      },
      ec);
  if (!driver) {
    return {};
  }

  return std::unique_ptr<Driver>(new Driver(std::move(driver), std::move(paths.snapshot), std::move(options)));
}

std::error_code Driver::Tick(TimeMs now) { return driver_->Tick(now); }

std::error_code Driver::SetReadOnly(bool read_only) { return driver_->SetReadOnly(read_only); }

std::error_code Driver::SetElectionTiming(TimeMs now, uint32_t timeout_ms, uint32_t jitter_ms, uint32_t heartbeat_ms) {
  return driver_->SetElectionTiming(now, timeout_ms, jitter_ms, heartbeat_ms);
}

std::error_code Driver::ScheduleCampaign(TimeMs now, uint32_t timeout_ms, uint32_t jitter_ms, uint32_t heartbeat_ms) {
  return driver_->ScheduleCampaign(now, timeout_ms, jitter_ms, heartbeat_ms);
}

std::error_code Driver::Receive(TimeMs now, RpcMethod method, const RpcPacket& request, RpcPacket& response) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  return detail::ReceivePacket(*driver_, now, method, request, response, append_limits_);
}

std::error_code detail::ReceivePacket(quorumkit::Driver& driver, TimeMs now, RpcMethod method, const RpcPacket& request,
                                      RpcPacket& response, AppendEntriesLimits limits,
                                      std::optional<std::string_view> sender) {
  if (method != RpcMethod::kAppendEntries && !request.attachment.empty()) {
    return Invalid();
  }

  RpcPacket packet;
  switch (method) {
    case RpcMethod::kPreVote:
    case RpcMethod::kRequestVote: {
      protocol::VoteRequest vote;
      if (auto ec = detail::DecodeVote(request.body, vote)) {
        return ec;
      }

      if (sender && vote.route.from != *sender) {
        return Invalid();
      }

      protocol::VoteResponse reply;
      if (auto ec = driver.ReceiveVote(now, vote, method == RpcMethod::kPreVote, reply)) {
        return ec;
      }

      if (auto ec = detail::EncodeVoteReply(reply, packet.body)) {
        return ec;
      }
      break;
    }
    case RpcMethod::kAppendEntries: {
      detail::DecodedAppend append;
      if (auto ec = detail::DecodeAppend(request.body, request.attachment, append, limits)) {
        return ec;
      }

      if (sender && append.header.route.from != *sender) {
        return Invalid();
      }

      std::vector<LogEntryView> views;
      if (auto ec = append.Views(views)) {
        return ec;
      }

      protocol::AppendResponse reply;
      if (auto ec = driver.ReceiveAppend(now, append.header, views, reply)) {
        return ec;
      }

      if (auto ec = detail::EncodeAppendReply(reply, packet.body)) {
        return ec;
      }
      break;
    }
    case RpcMethod::kTimeoutNow: {
      protocol::TransferRequest transfer;
      if (auto ec = detail::DecodeTransfer(request, transfer)) {
        return ec;
      }

      if (sender && transfer.route.from != *sender) {
        return Invalid();
      }

      protocol::TransferResponse reply;
      if (auto ec = driver.ReceiveTransfer(now, transfer, reply)) {
        return ec;
      }

      if (auto ec = detail::EncodeTransferReply(reply, packet)) {
        return ec;
      }
      break;
    }
    default:
      return std::make_error_code(std::errc::operation_not_supported);
  }

  response = std::move(packet);
  return {};
}

std::error_code Driver::Complete(TimeMs now, const RequestToken& token, const std::optional<RpcPacket>& reply) {
  return Complete(now, token, reply, token.queued_at);
}

std::error_code Driver::Complete(TimeMs now, const RequestToken& token, const std::optional<RpcPacket>& reply,
                                 TimeMs transport_send_ms) {
  const auto kind = Kind(token.method);
  if (!kind) {
    return std::make_error_code(std::errc::operation_not_supported);
  }

  const quorumkit::RequestToken request{
      .peer = token.peer,
      .kind = *kind,
      .term = token.term,
      .round = token.round,
      .id = *kind == RequestKind::kTransfer ? token.transfer_id : token.replication_id,
      .queued_at = token.queued_at,
      .origin = token.origin,
      .vote_ticket = token.vote_ticket};
  if (!reply || !DriverAccess::ExpectsReply(*driver_, request, now)) {
    return driver_->Complete(now, request, nullptr);
  }

  Reply decoded;
  if (auto ec = detail::DecodeReply(*kind, *reply, decoded)) {
    if (auto error = driver_->Complete(now, request, nullptr)) {
      return error;
    }

    return ec;
  }

  return driver_->Complete(now, request, &decoded, transport_send_ms);
}

std::vector<OutboundRequest> Driver::TakeRequests() {
  auto outgoing = driver_->TakeRequests();
  std::vector<OutboundRequest> requests;
  requests.reserve(outgoing.size());
  for (const auto& out : outgoing) {
    OutboundRequest request;
    if (EncodeRequest(out, snapshot_directory_, start_, snapshot_backend_.get(), snapshot_address_, request)) {
      // An unavailable snapshot reader or a failed encode is a failed send.
      DriverAccess::Drop(*driver_, out.token);
      continue;
    }

    requests.push_back(std::move(request));
  }

  return requests;
}

std::error_code Driver::BeginSnapshotInstall(TimeMs now, const RpcPacket& request,
                                             std::optional<SnapshotDownloadTask>& download, RpcPacket& response) {
  detail::DownloadOffer offer;
  if (auto ec = detail::DecodeSnapshot(request, offer, authorize_snapshot_source_)) {
    return ec;
  }

  SnapshotAdmission admission;
  const auto prepare = [&] { return detail::MakeSnapshotDirectory(snapshot_directory_); };
  if (auto ec = driver_->BeginSnapshotInstall(now, std::move(offer.request), prepare, admission)) {
    return ec;
  }

  if (const auto* reply = std::get_if<protocol::SnapshotResponse>(&admission)) {
    download.reset();
    return detail::EncodeSnapshotReply(*reply, response);
  }

  download = SnapshotDownloadTask{.id = std::get<uint64_t>(admission),
                                  .reader = std::move(offer.reader),
                                  .expected = std::move(offer.manifest),
                                  .storage = snapshot_directory_};
  return {};
}

std::error_code Driver::CompleteSnapshotInstall(TimeMs now, uint64_t id, StagedSnapshot* stage,
                                                const FollowerReceiver::LoadSnapshot& load, RpcPacket& response) {
  std::optional<StagedInstall> install;
  if (stage && snapshot_backend_) {
    install =
        detail::StageInstall(snapshot_directory_, *stage,
                             {.publish = [&] { return snapshot_backend_->Publish(*stage); },
                              .load = [&] { return snapshot_backend_->Load(detail::ToMetadata(stage->Manifest())); }});
  } else if (stage) {
    install = detail::StageInstall(snapshot_directory_, *stage, load);
  }

  protocol::SnapshotResponse reply;
  if (auto ec = driver_->CompleteSnapshotInstall(now, id, install ? &*install : nullptr, reply)) {
    return ec;
  }

  return detail::EncodeSnapshotReply(reply, response);
}

std::error_code Driver::SaveSnapshot(TimeMs now, const StagedSnapshot::Capture& capture) {
  if (snapshot_backend_) {
    return driver_->SaveSnapshot(now, [&](const auto& metadata) { return snapshot_backend_->Capture(metadata); });
  }

  return driver_->SaveSnapshot(now, detail::CaptureIn(snapshot_directory_, capture));
}

std::optional<TimeMs> Driver::NextDeadline() const { return driver_->NextDeadline(); }

std::error_code Driver::Submit(TimeMs now, uint64_t expected_term, std::string_view payload, LogPosition& position,
                               const Appended& appended) {
  return driver_->Submit(now, expected_term, payload, position, appended);
}

std::error_code Driver::AppendReadBarrier(TimeMs now, uint64_t expected_term, ReadBarrier& barrier) {
  return driver_->AppendReadBarrier(now, expected_term, barrier);
}

std::error_code Driver::CheckReadBarrier(const ReadBarrier& barrier) const {
  return driver_->CheckReadBarrier(barrier);
}

std::error_code Driver::BeginReadQuorum(TimeMs now, uint64_t expected_term, ReadQuorum& read) {
  return driver_->BeginReadQuorum(now, expected_term, read);
}

std::error_code Driver::CheckReadQuorum(const ReadQuorum& read) const { return driver_->CheckReadQuorum(read); }

std::error_code Driver::CheckReadLease(TimeMs now, uint64_t expected_term) {
  return driver_->CheckReadLease(now, expected_term);
}

std::error_code Driver::ChangeVoters(TimeMs now, uint64_t expected_term, std::vector<std::string> peers) {
  if (!detail::ValidPeers(peers)) {
    return Invalid();
  }

  return driver_->ChangeVoters(now, expected_term, std::move(peers));
}

std::error_code Driver::CancelVoterCatchup(TimeMs now, uint64_t expected_term) {
  return driver_->CancelVoterCatchup(now, expected_term);
}

std::error_code Driver::TransferLeadership(TimeMs now, uint64_t expected_term, std::optional<std::string> peer) {
  return driver_->TransferLeadership(now, expected_term, std::move(peer));
}

bool Driver::TransferInProgress() const { return driver_->TransferInProgress(); }

std::error_code Driver::GetView(ReplicaView& view) const {
  quorumkit::ReplicaView current;
  if (auto ec = driver_->GetView(current)) {
    return ec;
  }

  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  view = {.status = status,
          .known_leader = std::move(current.known_leader),
          .voters = std::move(current.voters),
          .configuration_index = current.configuration_index,
          .committed = current.committed,
          .applied = current.applied,
          .snapshot = current.snapshot,
          .changing_voters = current.changing_voters,
          .leader_ready = current.leader_ready,
          .transferring = current.transferring,
          .read_only = current.read_only,
          .replication = std::move(current.replication)};
  return {};
}

std::error_code Driver::GetStatus(Status& status) const { return DriverAccess::GetStatus(*driver_, status); }

uint64_t Driver::AppliedIndex() const { return driver_->AppliedIndex(); }

std::error_code Driver::ReadAppliedData(uint64_t index, std::optional<AppliedData>& entry) const {
  return driver_->ReadAppliedData(index, entry);
}

}  // namespace quorumkit::braft
