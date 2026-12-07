#ifndef QUORUMKIT_BRAFT_FOLLOWER_RECEIVER_HPP
#define QUORUMKIT_BRAFT_FOLLOWER_RECEIVER_HPP

#include <string>
#include <string_view>
#include <vector>

#include "quorumkit/braft/hard_state.hpp"
#include "quorumkit/braft/segment_log.hpp"
#include "quorumkit/replica.hpp"

namespace quorumkit::braft {

struct VoterConfiguration {
  std::vector<std::string> peers;
  std::vector<std::string> old_peers;
};

struct FollowerOptions {
  std::filesystem::path data_directory;
  std::string group_id;
  std::string local_peer;
  LogPosition snapshot{};
  VoterConfiguration snapshot_voters;
  SegmentLog::Options log_options{};
};

struct VoteCall {
  uint64_t term;
  std::string body;
};

// Own the consensus state and storage for one replica directory. The host
// authenticates the sender and calls the receiver on one thread. The host
// loads the snapshot and passes its position and voter lists on open.
class FollowerReceiver final {
 public:
  [[nodiscard]] static std::unique_ptr<FollowerReceiver> Open(FollowerOptions options, std::error_code& ec);

  // A reply is available only after all changed state is durable.
  [[nodiscard]] std::error_code PreVote(std::string_view request, std::string& response);
  [[nodiscard]] std::error_code RequestVote(std::string_view request, std::string& response);
  [[nodiscard]] std::error_code AppendEntries(std::string_view request, std::string_view attachment,
                                              std::string& response);

  // Call after the election timeout and pre-vote. A successful campaign
  // status always follows a durable self vote.
  [[nodiscard]] std::error_code BeginCampaign(Status& status);
  [[nodiscard]] std::error_code GetStatus(Status& status) const;
  [[nodiscard]] std::error_code MakeVoteRequest(std::string_view peer, VoteCall& call) const;
  [[nodiscard]] std::error_code ReceiveVoteReply(std::string_view peer, uint64_t request_term,
                                                 std::string_view response, Status& status);

  // The host reads and applies these entries in index order after the snapshot.
  [[nodiscard]] uint64_t CommitIndex() const;
  [[nodiscard]] std::error_code ReadCommitted(int64_t index, StoredLogRecord& record) const;
  [[nodiscard]] const VoterConfiguration& LatestVoters() const;

 private:
  FollowerReceiver(FollowerOptions options, HardState durable, Replica replica, std::unique_ptr<SegmentLog> log);

  [[nodiscard]] std::error_code Vote(std::string_view request, std::string& response, bool pre_vote);
  [[nodiscard]] std::error_code RecoverVoters();
  [[nodiscard]] std::error_code Persist(quorumkit::HardState state);
  [[nodiscard]] uint64_t PeerNumber(std::string_view peer);

  FollowerOptions options_;
  HardState durable_;
  Replica replica_;
  std::unique_ptr<SegmentLog> log_;
  std::vector<uint64_t> terms_;
  std::vector<std::string> peer_ids_;
  VoterConfiguration voters_;
  uint64_t configuration_index_;
  uint64_t committed_;
  bool failed_ = false;
};

}  // namespace quorumkit::braft

#endif
