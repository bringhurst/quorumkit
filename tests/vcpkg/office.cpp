// Can the Registry name voter 7 on the port brpc picked for this process?
#include <braft/raft.h>

#include <iostream>
#include <system_error>

#include "quorumkit/braft/live_replica.hpp"

int main() {
  // Only inspect the address. The listener refuses every incoming RPC.
  std::error_code error;
  auto server = quorumkit::braft::LiveRuntime::Start(
      {.listen = "127.0.0.1:0", .authorize = [](auto, const auto&) { return false; }}, error);
  if (!server) {
    std::cerr << error.message() << '\n';
    return 1;
  }

  const braft::PeerId local(server->Address() + ":7");
  braft::Node voter("fees", local);
  const auto id = voter.node_id();
  if (local.is_empty() || id.peer_id != local) return 1;

  std::cout << id.group_id << ": voter " << id.peer_id.idx << '\n';
}
