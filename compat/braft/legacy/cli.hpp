#ifndef QUORUMKIT_BRAFT_LEGACY_CLI_HPP
#define QUORUMKIT_BRAFT_LEGACY_CLI_HPP

#include <braft/cli.h>

namespace quorumkit::braft::legacy {

struct Leader {
  ::braft::PeerId peer;
  std::string id;
};

[[nodiscard]] butil::Status FindLeader(const ::braft::GroupId& group, const ::braft::Configuration& voters,
                                       const ::braft::cli::CliOptions& options, Leader& leader);

}  // namespace quorumkit::braft::legacy

#endif
