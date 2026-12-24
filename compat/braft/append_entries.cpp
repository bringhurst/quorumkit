#include "quorumkit/braft/append_entries.hpp"

#include <limits>
#include <new>
#include <utility>

#include "append_entries.pb.h"
#include "append_limits.hpp"
#include "peer_lists.hpp"

namespace quorumkit::braft {
namespace {

namespace wire = compat::wire;

constexpr auto kMaxBodySize = static_cast<std::size_t>(std::numeric_limits<int>::max());

std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

std::error_code TooLarge() { return std::make_error_code(std::errc::message_size); }

using detail::ValidId;
using detail::ValidPeers;

bool ValidEntry(const AppendEntry& entry, int64_t previous_term, int64_t leader_term) {
  if (entry.term <= 0 || entry.term < previous_term || entry.term > leader_term || entry.data.size() > kMaxBodySize) {
    return false;
  }

  switch (entry.type) {
    case EntryType::kData:
      return entry.peers.empty() && entry.old_peers.empty();
    case EntryType::kNoOp:
      return entry.data.empty() && entry.peers.empty() && entry.old_peers.empty();
    case EntryType::kConfiguration:
      return entry.data.empty() && !entry.peers.empty() && ValidPeers(entry.peers) && ValidPeers(entry.old_peers);
  }

  return false;
}

bool ValidRequest(const AppendEntriesRequest& request, std::size_t count) {
  return ValidId(request.group_id) && ValidId(request.server_id) && ValidId(request.peer_id) && request.term > 0 &&
         request.prev_log_term >= 0 && request.prev_log_term <= request.term && request.prev_log_index >= 0 &&
         (request.prev_log_index == 0) == (request.prev_log_term == 0) && request.committed_index >= 0 &&
         count <= static_cast<uint64_t>(std::numeric_limits<int64_t>::max() - request.prev_log_index);
}

template <typename Message>
bool Parse(std::string_view body, Message& message) {
  return body.size() <= kMaxBodySize && message.ParseFromArray(body.data(), static_cast<int>(body.size()));
}

template <typename Message>
std::error_code Serialize(const Message& message, std::string& body) {
  if (message.ByteSizeLong() > kMaxBodySize) {
    return std::make_error_code(std::errc::message_size);
  }

  std::string result;
  if (!message.SerializeToString(&result)) {
    return std::make_error_code(std::errc::io_error);
  }

  body = std::move(result);
  return {};
}

}  // namespace

bool detail::FitsAppendLimits(const google::protobuf::Message& request, std::size_t attachment_bytes,
                              AppendEntriesLimits limits) {
  const auto* fields = request.GetReflection();
  const auto* entries = request.GetDescriptor()->FindFieldByName("entries");
  const int count = fields->FieldSize(request, entries);
  if (static_cast<std::size_t>(count) > limits.max_entries || attachment_bytes > limits.max_bytes) {
    return false;
  }

  auto bytes = limits.max_bytes - attachment_bytes;
  auto voters = limits.max_voters;
  const auto* type = entries->message_type();
  const auto lists = {type->FindFieldByName("peers"), type->FindFieldByName("old_peers")};
  std::string scratch;
  for (int i = 0; i < count; ++i) {
    const auto& entry = fields->GetRepeatedMessage(request, entries, i);
    const auto* meta = entry.GetReflection();
    for (const auto* list : lists) {
      const int size = meta->FieldSize(entry, list);
      if (static_cast<std::size_t>(size) > voters) {
        return false;
      }

      voters -= static_cast<std::size_t>(size);
      for (int j = 0; j < size; ++j) {
        const auto& peer = meta->GetRepeatedStringReference(entry, list, j, &scratch);
        if (peer.size() > bytes) {
          return false;
        }

        bytes -= peer.size();
      }
    }
  }

  return true;
}

std::error_code DecodeAppendEntries(std::string_view body, std::string_view attachment, AppendEntriesRequest& request,
                                    AppendEntriesLimits limits) try {
  if (!limits.Valid()) {
    return Invalid();
  }

  if (attachment.size() > limits.max_bytes) {
    return TooLarge();
  }

  wire::AppendEntriesRequest message;
  if (!Parse(body, message)) {
    return Invalid();
  }

  if (!detail::FitsAppendLimits(message, attachment.size(), limits)) {
    return TooLarge();
  }

  AppendEntriesRequest decoded{.group_id = message.group_id(),
                               .server_id = message.server_id(),
                               .peer_id = message.peer_id(),
                               .term = message.term(),
                               .prev_log_term = message.prev_log_term(),
                               .prev_log_index = message.prev_log_index(),
                               .committed_index = message.committed_index(),
                               .entries = {}};
  if (!ValidRequest(decoded, message.entries_size())) {
    return Invalid();
  }

  decoded.entries.reserve(message.entries_size());
  int64_t previous_term = decoded.prev_log_term;
  for (const auto& meta : message.entries()) {
    const int64_t length = meta.data_len();
    if (length < 0 || static_cast<uint64_t>(length) > attachment.size()) {
      return Invalid();
    }

    AppendEntry entry{.term = meta.term(),
                      .type = static_cast<EntryType>(meta.type()),
                      .data = attachment.substr(0, static_cast<std::size_t>(length)),
                      .peers = {meta.peers().begin(), meta.peers().end()},
                      .old_peers = {meta.old_peers().begin(), meta.old_peers().end()}};
    if (!ValidEntry(entry, previous_term, decoded.term)) {
      return Invalid();
    }

    attachment.remove_prefix(entry.data.size());
    previous_term = entry.term;
    decoded.entries.push_back(std::move(entry));
  }

  if (!attachment.empty()) {
    return Invalid();
  }

  request = std::move(decoded);
  return {};
} catch (const std::bad_alloc&) {
  return std::make_error_code(std::errc::not_enough_memory);
}

std::error_code EncodeAppendEntries(const AppendEntriesRequest& request, std::string& body, std::string& attachment) {
  if (&body == &attachment || !ValidRequest(request, request.entries.size())) {
    return Invalid();
  }

  wire::AppendEntriesRequest message;
  message.set_group_id(request.group_id);
  message.set_server_id(request.server_id);
  message.set_peer_id(request.peer_id);
  message.set_term(request.term);
  message.set_prev_log_term(request.prev_log_term);
  message.set_prev_log_index(request.prev_log_index);
  message.set_committed_index(request.committed_index);

  std::string data;
  int64_t previous_term = request.prev_log_term;
  for (const auto& entry : request.entries) {
    if (!ValidEntry(entry, previous_term, request.term)) {
      return Invalid();
    }

    auto* meta = message.add_entries();
    meta->set_term(entry.term);
    meta->set_type(static_cast<wire::EntryType>(entry.type));
    meta->set_data_len(static_cast<int64_t>(entry.data.size()));
    for (const auto& peer : entry.peers) {
      meta->add_peers(peer);
    }

    for (const auto& peer : entry.old_peers) {
      meta->add_old_peers(peer);
    }

    if (!entry.data.empty()) {
      data.append(entry.data);
    }

    previous_term = entry.term;
  }

  if (auto ec = Serialize(message, body)) {
    return ec;
  }

  attachment = std::move(data);
  return {};
}

std::error_code DecodeAppendResponse(std::string_view body, AppendEntriesResponse& response) {
  wire::AppendEntriesResponse message;
  if (!Parse(body, message) || message.term() < 0 || message.last_log_index() < 0) {
    return Invalid();
  }

  response = {.term = message.term(), .success = message.success(), .last_log_index = {}, .readonly = {}};
  if (message.has_last_log_index()) {
    response.last_log_index = message.last_log_index();
  }

  if (message.has_readonly()) {
    response.readonly = message.readonly();
  }

  const auto& conflict = message.conflict();
  if (!response.success && conflict.term() > 0 && conflict.term() <= response.term && conflict.first_index() > 0) {
    response.conflict = AppendConflict{.term = conflict.term(), .first_index = conflict.first_index()};
  }

  return {};
}

std::error_code EncodeAppendResponse(const AppendEntriesResponse& response, std::string& body) {
  if (response.term < 0 || response.last_log_index.value_or(0) < 0) {
    return Invalid();
  }

  wire::AppendEntriesResponse message;
  message.set_term(response.term);
  message.set_success(response.success);
  if (response.last_log_index) {
    message.set_last_log_index(*response.last_log_index);
  }

  if (response.readonly) {
    message.set_readonly(*response.readonly);
  }

  if (!response.success && response.conflict && response.conflict->term > 0 &&
      response.conflict->term <= response.term && response.conflict->first_index > 0) {
    auto* conflict = message.mutable_conflict();
    conflict->set_term(response.conflict->term);
    conflict->set_first_index(response.conflict->first_index);
  }

  return Serialize(message, body);
}

}  // namespace quorumkit::braft
