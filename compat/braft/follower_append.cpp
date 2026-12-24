#include <algorithm>
#include <utility>

#include "packets.hpp"
#include "replica_state.hpp"

// Where is Ada's order in an AppendEntries call? The protobuf body gives
// the length of her command. The attachment carries the bytes. The views
// passed to Raft borrow their contents from the decoded packet.

namespace quorumkit::braft {

std::error_code FollowerReceiver::AppendEntries(std::string_view request, std::string_view attachment,
                                                std::string& response, bool* leader_contact) {
  raft::Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  detail::DecodedAppend packet;
  if (auto ec = detail::DecodeAppend(request, attachment, packet, append_limits_)) {
    return ec;
  }

  std::vector<raft::LogEntryView> views;
  if (auto ec = packet.Views(views)) {
    return ec;
  }

  raft::protocol::AppendResponse reply;
  bool contact;
  if (auto ec = state_->ReceiveAppend(packet.header, views, reply, contact)) {
    return ec;
  }

  if (auto ec = detail::EncodeAppendReply(reply, response)) {
    return ec;
  }

  if (leader_contact) {
    *leader_contact = contact;
  }

  return {};
}

std::error_code FollowerReceiver::MakeAppendRequest(std::string_view peer, std::size_t max_entries,
                                                    std::size_t max_bytes, AppendCall& call) {
  const raft::detail::ReplicaState::AppendLimits limits{.entries = std::min(max_entries, append_limits_.max_entries),
                                                        .bytes = std::min(max_bytes, append_limits_.max_bytes),
                                                        .voters = append_limits_.max_voters};

  raft::detail::ReplicaState::AppendBatch batch;
  if (auto ec = state_->BuildAppend(peer, limits, batch)) {
    return ec;
  }

  AppendCall next{.id = batch.id, .body = {}, .attachment = {}};
  if (auto ec = detail::EncodeAppend(batch.request, next.body, next.attachment)) {
    // BuildAppend reserved a call ID. No reply will arrive to release it.
    if (auto release = state_->CompleteAppend(peer, batch.id, nullptr, nullptr)) {
      return release;
    }

    return ec;
  }

  call = std::move(next);
  return {};
}

std::error_code FollowerReceiver::FinishAppend(std::string_view peer, uint64_t call_id,
                                               std::optional<std::string_view> response, bool* contact) {
  if (!response) {
    return state_->CompleteAppend(peer, call_id, nullptr, contact);
  }

  if (contact) {
    *contact = false;
  }

  raft::Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  // A reply can arrive after we retry. Leave the newer call in place.
  if (status.role != QUORUMKIT_RAFT_LEADER || !state_->HasPendingAppend(peer, call_id)) {
    return {};
  }

  raft::protocol::AppendResponse reply;
  if (auto ec = detail::DecodeAppendReply(*response, reply)) {
    if (auto release = state_->CompleteAppend(peer, call_id, nullptr, contact)) {
      return release;
    }

    return ec;
  }

  return state_->CompleteAppend(peer, call_id, &reply, contact);
}

}  // namespace quorumkit::braft
