#ifndef QUORUMKIT_BRAFT_APPEND_ENTRIES_HPP
#define QUORUMKIT_BRAFT_APPEND_ENTRIES_HPP

#include <optional>
#include <vector>

#include "quorumkit/braft/log_record.hpp"

namespace quorumkit::braft {

struct AppendEntry {
  int64_t term;
  EntryType type;
  std::string_view data;
  std::vector<std::string> peers;
  std::vector<std::string> old_peers;
};

struct AppendEntriesRequest {
  std::string group_id;
  std::string server_id;
  std::string peer_id;
  int64_t term;
  int64_t prev_log_term;
  int64_t prev_log_index;
  int64_t committed_index;
  std::vector<AppendEntry> entries;
};

struct AppendConflict {
  int64_t term;
  int64_t first_index;
};

struct AppendEntriesResponse {
  int64_t term;
  bool success;
  std::optional<int64_t> last_log_index;
  std::optional<bool> readonly;
  std::optional<AppendConflict> conflict{};
};

// Decode a braft protobuf body and its brpc attachment. Entry data aliases
// the attachment. A failed decode leaves the output unchanged.
[[nodiscard]] std::error_code DecodeAppendEntries(std::string_view body, std::string_view attachment,
                                                  AppendEntriesRequest& request);
[[nodiscard]] std::error_code EncodeAppendEntries(const AppendEntriesRequest& request, std::string& body,
                                                  std::string& attachment);

[[nodiscard]] std::error_code DecodeAppendResponse(std::string_view body, AppendEntriesResponse& response);
[[nodiscard]] std::error_code EncodeAppendResponse(const AppendEntriesResponse& response, std::string& body);

}  // namespace quorumkit::braft

#endif
