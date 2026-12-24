#ifndef QUORUMKIT_BRAFT_PACKETS_HPP
#define QUORUMKIT_BRAFT_PACKETS_HPP

#include "packets/dispatch.hpp"
#include "quorumkit/braft/follower_receiver.hpp"
#include "quorumkit/raft/snapshot.hpp"

namespace quorumkit::braft::detail {

struct DecodedAppend {
  raft::protocol::AppendHeader header;
  std::vector<AppendEntry> entries;

  [[nodiscard]] std::error_code Views(std::vector<raft::LogEntryView>& views) const;
};

[[nodiscard]] std::error_code DecodeAppend(std::string_view body, std::string_view attachment, DecodedAppend& request,
                                           AppendEntriesLimits limits = {});
[[nodiscard]] std::error_code EncodeAppend(const raft::protocol::AppendRequest& request, std::string& body,
                                           std::string& attachment);
[[nodiscard]] std::error_code EncodeAppendReply(const raft::protocol::AppendResponse& response, std::string& body);
[[nodiscard]] std::error_code DecodeAppendReply(std::string_view body, raft::protocol::AppendResponse& response);

[[nodiscard]] std::error_code DecodeVote(std::string_view body, raft::protocol::VoteRequest& request);
[[nodiscard]] std::error_code EncodeVote(const raft::protocol::VoteRequest& request, std::string& body);
[[nodiscard]] std::error_code EncodeVoteReply(const raft::protocol::VoteResponse& response, std::string& body);
[[nodiscard]] std::error_code DecodeVoteReply(std::string_view body, raft::protocol::VoteResponse& response);

[[nodiscard]] std::error_code DecodeTransfer(const RpcPacket& packet, raft::protocol::TransferRequest& request);
[[nodiscard]] std::error_code EncodeTransfer(const raft::protocol::TransferRequest& request, RpcPacket& packet);
[[nodiscard]] std::error_code EncodeTransferReply(const raft::protocol::TransferResponse& response, RpcPacket& packet);
[[nodiscard]] std::error_code DecodeTransferReply(const RpcPacket& packet, raft::protocol::TransferResponse& response);

struct DownloadOffer {
  raft::protocol::SnapshotRequest request;
  RemoteSnapshotReader reader;
  SnapshotManifest manifest;
};

[[nodiscard]] raft::SnapshotMetadata ToMetadata(const SnapshotManifest& manifest);
[[nodiscard]] std::error_code DecodeSnapshot(const RpcPacket& packet, DownloadOffer& offer,
                                             const AuthorizeSnapshotSource& authorize = {});
[[nodiscard]] std::error_code EncodeSnapshot(const std::filesystem::path& storage, const StartSnapshotReader& start,
                                             const raft::protocol::SnapshotRequest& request, SnapshotCall& call,
                                             std::string_view advertised_address = {});
[[nodiscard]] std::error_code EncodeSnapshotOffer(const raft::protocol::SnapshotRequest& request,
                                                  SnapshotExport offered, SnapshotCall& call,
                                                  std::string_view advertised_address);
[[nodiscard]] std::error_code DecodeSnapshotReply(const RpcPacket& packet, raft::protocol::SnapshotResponse& response);
[[nodiscard]] std::error_code MakeSnapshotDirectory(const std::filesystem::path& directory);
[[nodiscard]] raft::StagedInstall StageInstall(const std::filesystem::path& directory, StagedSnapshot& stage,
                                               const FollowerReceiver::LoadSnapshot& load);
[[nodiscard]] raft::StagedInstall StageInstall(const std::filesystem::path& directory, const StagedSnapshot& stage,
                                               raft::SnapshotActions actions);
[[nodiscard]] raft::CaptureSnapshot CaptureIn(const std::filesystem::path& directory,
                                              const StagedSnapshot::Capture& capture);

}  // namespace quorumkit::braft::detail

#endif
