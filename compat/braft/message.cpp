#include "quorumkit/braft/message.hpp"

#include "quorumkit/braft/follower_receiver.hpp"

namespace quorumkit::braft {

std::error_code HandleFollowerRpc(FollowerReceiver& replica, RpcMethod method, const RpcPacket& request,
                                  RpcPacket& response, bool* reset_election) {
  if (reset_election) {
    *reset_election = false;
  }

  if (method == RpcMethod::kAppendEntries) {
    return replica.AppendEntries(request.body, request.attachment, response.body, reset_election);
  }

  if (!request.attachment.empty()) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  switch (method) {
    case RpcMethod::kPreVote:
      return replica.PreVote(request.body, response.body);
    case RpcMethod::kRequestVote:
      return replica.RequestVote(request.body, response.body, reset_election);
    case RpcMethod::kTimeoutNow:
      return replica.TimeoutNow(request, response);
    default:
      return std::make_error_code(std::errc::operation_not_supported);
  }
}

}  // namespace quorumkit::braft
