// When does this voter put Steve on the sign for file 1042?
#include "quorumkit/raft/peer.hpp"

#include <chrono>
#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <utility>

namespace raft = quorumkit::raft;
using namespace std::chrono_literals;

int main(int argc, char** argv) try {
  if (argc != 5) {
    return 1;
  }

  std::string sign = "Dave";
  auto apply = [&](raft::AppliedData entry) { sign = std::move(entry.data); };

  auto peer = raft::Peer::Create({"registry", argv[1], argv[2], apply}, {"a", "b", "c"});
  peer.Connect(argv[3], 500ms);

  std::optional<raft::LogPosition> proposal;
  while (sign == "Dave") {
    // A failed start can leave this voter waiting for a majority.
    if (!std::filesystem::exists(argv[4])) {
      return 1;
    }

    const auto status = peer.GetStatus();
    if (status.leader_ready && !proposal) {
      proposal = peer.Propose(status.term, "Steve");
    }

    peer.Step();
  }

  std::cout << argv[1] << ": " << sign << std::endl;

  // The other offices may still need this voter to learn the commit.
  while (std::filesystem::exists(argv[4])) {
    peer.Step(50ms);
  }

  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
