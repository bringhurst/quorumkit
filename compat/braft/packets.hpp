#ifndef QUORUMKIT_BRAFT_PACKETS_HPP
#define QUORUMKIT_BRAFT_PACKETS_HPP

#include "quorumkit/braft/append_entries.hpp"
#include "quorumkit/braft/follower_receiver.hpp"
#include "quorumkit/braft/message.hpp"
#include "quorumkit/driver.hpp"
#include "quorumkit/snapshot.hpp"

namespace quorumkit::braft::detail {

// The transport owns snapshot delivery. Share the other RPCs across transports.
[[nodiscard]] std::error_code EncodePacket(const quorumkit::OutboundRequest& out, RpcMethod& method, RpcPacket& packet);

// Packet transports can pass the authenticated sender for a check before dispatch.
[[nodiscard]] std::error_code ReceivePacket(quorumkit::Driver& driver, TimeMs now, RpcMethod method,
                                            const RpcPacket& request, RpcPacket& response, AppendEntriesLimits limits,
                                            std::optional<std::string_view> sender = {});
[[nodiscard]] std::error_code DecodeReply(RequestKind kind, const RpcPacket& packet, Reply& reply);

struct DecodedAppend {
  protocol::AppendHeader header;
  std::vector<AppendEntry> entries;

  [[nodiscard]] std::error_code Views(std::vector<LogEntryView>& views) const;
};

[[nodiscard]] std::error_code DecodeAppend(std::string_view body, std::string_view attachment, DecodedAppend& request,
                                           AppendEntriesLimits limits = {});
[[nodiscard]] std::error_code EncodeAppend(const protocol::AppendRequest& request, std::string& body,
                                           std::string& attachment);
[[nodiscard]] std::error_code EncodeAppendReply(const protocol::AppendResponse& response, std::string& body);
[[nodiscard]] std::error_code DecodeAppendReply(std::string_view body, protocol::AppendResponse& response);

[[nodiscard]] std::error_code DecodeVote(std::string_view body, protocol::VoteRequest& request);
[[nodiscard]] std::error_code EncodeVote(const protocol::VoteRequest& request, std::string& body);
[[nodiscard]] std::error_code EncodeVoteReply(const protocol::VoteResponse& response, std::string& body);
[[nodiscard]] std::error_code DecodeVoteReply(std::string_view body, protocol::VoteResponse& response);

[[nodiscard]] std::error_code DecodeTransfer(const RpcPacket& packet, protocol::TransferRequest& request);
[[nodiscard]] std::error_code EncodeTransfer(const protocol::TransferRequest& request, RpcPacket& packet);
[[nodiscard]] std::error_code EncodeTransferReply(const protocol::TransferResponse& response, RpcPacket& packet);
[[nodiscard]] std::error_code DecodeTransferReply(const RpcPacket& packet, protocol::TransferResponse& response);

struct DownloadOffer {
  protocol::SnapshotRequest request;
  RemoteSnapshotReader reader;
  SnapshotManifest manifest;
};

[[nodiscard]] SnapshotMetadata ToMetadata(const SnapshotManifest& manifest);
[[nodiscard]] std::error_code DecodeSnapshot(const RpcPacket& packet, DownloadOffer& offer,
                                             const AuthorizeSnapshotSource& authorize = {});
[[nodiscard]] std::error_code EncodeSnapshot(const std::filesystem::path& storage, const StartSnapshotReader& start,
                                             const protocol::SnapshotRequest& request, SnapshotCall& call,
                                             std::string_view advertised_address = {});
[[nodiscard]] std::error_code EncodeSnapshotOffer(const protocol::SnapshotRequest& request, SnapshotExport offered,
                                                  SnapshotCall& call, std::string_view advertised_address);
[[nodiscard]] std::error_code EncodeSnapshotReply(const protocol::SnapshotResponse& response, RpcPacket& packet);
[[nodiscard]] std::error_code DecodeSnapshotReply(const RpcPacket& packet, protocol::SnapshotResponse& response);
[[nodiscard]] std::error_code MakeSnapshotDirectory(const std::filesystem::path& directory);
[[nodiscard]] StagedInstall StageInstall(const std::filesystem::path& directory, StagedSnapshot& stage,
                                         const FollowerReceiver::LoadSnapshot& load);
[[nodiscard]] StagedInstall StageInstall(const std::filesystem::path& directory, const StagedSnapshot& stage,
                                         SnapshotActions actions);
[[nodiscard]] CaptureSnapshot CaptureIn(const std::filesystem::path& directory, const StagedSnapshot::Capture& capture);

}  // namespace quorumkit::braft::detail

#endif
