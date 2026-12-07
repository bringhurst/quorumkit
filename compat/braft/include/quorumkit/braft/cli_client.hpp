#ifndef QUORUMKIT_BRAFT_CLI_CLIENT_HPP
#define QUORUMKIT_BRAFT_CLI_CLIENT_HPP

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

namespace brpc {
class Channel;
}

namespace quorumkit::braft {

// Blocking administrative calls on a caller-owned baidu_std channel.
// Use a channel to the named peer. The caller owns credentials and timeouts.
// Calls use the channel's retry policy unless noted. They never follow a
// redirect or open another channel.
class CliClient final {
 public:
  CliClient(brpc::Channel& channel, std::string_view group, std::string_view peer);

  // Report the contacted replica's view. This is not a read barrier.
  [[nodiscard]] std::error_code GetLeader(std::string& leader) const;
  [[nodiscard]] std::error_code CaptureSnapshot() const;

  // Address these calls to the current leader. A transfer reply reports
  // admission. Voter change success follows local apply of the final list.
  [[nodiscard]] std::error_code TransferLeadership(std::optional<std::string_view> target = std::nullopt) const;
  [[nodiscard]] std::error_code AddVoter(std::string_view voter) const;
  [[nodiscard]] std::error_code RemoveVoter(std::string_view voter) const;
  [[nodiscard]] std::error_code ChangeVoters(std::span<const std::string> voters) const;

  // Disaster recovery on a stock replica. Fence the old quorum first.
  // Send one request to the named peer. Check the target if the reply is lost.
  [[nodiscard]] std::error_code ResetVoters(std::span<const std::string> voters) const;

 private:
  brpc::Channel& channel_;
  std::string group_;
  std::string peer_;
};

}  // namespace quorumkit::braft

#endif
