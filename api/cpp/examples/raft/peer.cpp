#include "quorumkit/raft/peer.hpp"

#include <exception>
#include <iostream>
#include <optional>
#include <string>
#include <utility>

#include "pipes.hpp"

namespace raft = quorumkit::raft;

int main(int argc, char** argv) try {
  if (argc != 3) {
    return 1;
  }

  std::string sign = "Moon";
  auto apply = [&](raft::AppliedData order) { sign = std::move(order.data); };
  auto peer = raft::Peer::Create({"moon", argv[1], argv[2], apply}, {"a", "b", "c"});

  shop::Pipes pipes;
  std::optional<raft::LogPosition> proposal;
  while (sign == "Moon") {
    const auto status = peer.GetStatus();
    if (status.leader_ready && !proposal) {
      proposal = peer.Propose(status.term, "Steve");
    }

    pipes.Step(peer);
  }

  pipes.Report(peer, argv[1], sign);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
