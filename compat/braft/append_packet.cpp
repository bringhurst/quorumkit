#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "quorumkit/braft/append_entries.hpp"
#include "quorumkit/braft/follower_receiver.hpp"
#include "replica_state.hpp"
#include "segment_storage.hpp"

namespace quorumkit::braft {
namespace {

constexpr std::size_t kMaxReplyBytes = 4096;

}  // namespace

std::error_code FollowerReceiver::AppendEntries(std::string_view request, std::string_view attachment,
                                                std::string& response, bool* leader_contact) {
  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  AppendEntriesRequest packet;
  if (auto ec = DecodeAppendEntries(request, attachment, packet)) {
    return ec;
  }

  const protocol::AppendHeader header{.route = {.group = std::move(packet.group_id),
                                                .from = std::move(packet.server_id),
                                                .to = std::move(packet.peer_id)},
                                      .term = static_cast<uint64_t>(packet.term),
                                      .previous = {.term = static_cast<uint64_t>(packet.prev_log_term),
                                                   .index = static_cast<uint64_t>(packet.prev_log_index)},
                                      .leader_commit = static_cast<uint64_t>(packet.committed_index)};
  std::vector<LogEntryView> entries;
  entries.reserve(packet.entries.size());
  for (const auto& entry : packet.entries) {
    entries.push_back({.term = static_cast<uint64_t>(entry.term),
                       .kind = detail::ToEntryKind(entry.type),
                       .data = entry.data,
                       .voters = entry.peers,
                       .old_voters = entry.old_peers});
  }

  protocol::AppendResponse reply;
  bool contact;
  if (auto ec = state_->ReceiveAppend(header, entries, reply, contact)) {
    return ec;
  }

  AppendEntriesResponse encoded{
      .term = static_cast<int64_t>(reply.term), .success = reply.success, .last_log_index = {}, .readonly = {}};
  if (reply.last_index) {
    encoded.last_log_index = static_cast<int64_t>(*reply.last_index);
  }

  if (auto ec = EncodeAppendResponse(encoded, response)) {
    return ec;
  }

  if (leader_contact) {
    *leader_contact = contact;
  }

  return {};
}

std::error_code FollowerReceiver::MakeAppendRequest(std::string_view peer, std::size_t max_entries,
                                                    std::size_t max_bytes, AppendCall& call) {
  quorumkit::detail::ReplicaState::AppendBatch batch;
  if (auto ec = state_->BuildAppend(peer, max_entries, max_bytes, batch)) {
    return ec;
  }

  auto& header = batch.request.header;
  AppendEntriesRequest packet{.group_id = std::move(header.route.group),
                              .server_id = std::move(header.route.from),
                              .peer_id = std::move(header.route.to),
                              .term = static_cast<int64_t>(header.term),
                              .prev_log_term = static_cast<int64_t>(header.previous.term),
                              .prev_log_index = static_cast<int64_t>(header.previous.index),
                              .committed_index = static_cast<int64_t>(header.leader_commit),
                              .entries = {}};
  packet.entries.reserve(batch.request.entries.size());
  for (auto& entry : batch.request.entries) {
    packet.entries.push_back({.term = static_cast<int64_t>(entry.term),
                              .type = detail::ToEntryType(entry.kind),
                              .data = entry.data,
                              .peers = std::move(entry.voters.peers),
                              .old_peers = std::move(entry.voters.old_peers)});
  }

  AppendCall next{.id = batch.id, .body = {}, .attachment = {}};
  if (auto ec = EncodeAppendEntries(packet, next.body, next.attachment)) {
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

  Status status;
  if (auto ec = GetStatus(status)) {
    return ec;
  }

  if (status.role != QUORUMKIT_LEADER || !state_->HasPendingAppend(peer, call_id)) {
    return {};
  }

  AppendEntriesResponse packet;
  auto ec = response->size() > kMaxReplyBytes ? std::make_error_code(std::errc::message_size)
                                              : DecodeAppendResponse(*response, packet);
  if (ec) {
    if (auto release = state_->CompleteAppend(peer, call_id, nullptr, contact)) {
      return release;
    }

    return ec;
  }

  protocol::AppendResponse reply{
      .term = static_cast<uint64_t>(packet.term), .success = packet.success, .last_index = {}};
  if (packet.last_log_index) {
    reply.last_index = static_cast<uint64_t>(*packet.last_log_index);
  }

  return state_->CompleteAppend(peer, call_id, &reply, contact);
}

}  // namespace quorumkit::braft
