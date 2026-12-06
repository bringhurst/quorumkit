#ifndef QUORUMKIT_BRAFT_VOTE_RECEIVER_HPP
#define QUORUMKIT_BRAFT_VOTE_RECEIVER_HPP

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "quorumkit/braft/hard_state.hpp"
#include "quorumkit/replica.hpp"

namespace quorumkit::braft {

struct VoterOptions {
  std::filesystem::path metadata_directory;
  std::string group_id;
  std::string local_peer;
  std::vector<std::string> voters;
  LogPosition last_log{};
};

// A follower RequestVote handler for a fixed voter list. The host owns the
// directory and runs all calls on the replica's thread.
class VoteReceiver final {
 public:
  [[nodiscard]] static std::optional<VoteReceiver> Open(VoterOptions options, std::error_code& ec);

  // Decode and encode braft protobuf bodies. Return a reply only after sync.
  [[nodiscard]] std::error_code RequestVote(std::string_view request, std::string& response);

 private:
  VoteReceiver(VoterOptions options, HardState durable, Replica replica);

  VoterOptions options_;
  HardState durable_;
  Replica replica_;
  bool failed_ = false;
};

}  // namespace quorumkit::braft

#endif
