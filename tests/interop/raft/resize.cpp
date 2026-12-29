// Does the next membership read name the entry on the receipt?
// Let the launcher compare the two after every change (Raft §6).
#include <cassert>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

#include "quorumkit/raft/peer.hpp"

namespace {

using namespace std::chrono_literals;
using quorumkit::raft::MembershipView;
using quorumkit::raft::Peer;

Peer Open(Peer::Options options, bool reopen) {
  if (reopen) {
    return Peer::Reopen(std::move(options));
  }
  if (options.local == "a") {
    return Peer::Create(std::move(options), {"a"});
  }

  return Peer::JoinAsLearner(std::move(options));
}

MembershipView Membership(Peer& peer, uint64_t term) {
  const auto read = peer.ReadMembership(term);
  auto view = peer.CheckMembership(read);
  while (!view) {
    peer.Step();
    view = peer.CheckMembership(read);
  }

  assert(!view->target && view->voters.old_peers.empty());
  std::cout << view->group << ' ' << view->term << ' ' << view->configuration_index << ' ' << view->applied << ' ';
  for (const auto& voter : view->voters.peers) {
    std::cout << voter;
  }
  std::cout << std::endl;
  return *view;
}

enum class Edit { kAdd, kRemove };

void Change(Peer& peer, uint64_t term, Edit edit, std::string_view names) {
  for (const char name : names) {
    const auto approved = Membership(peer, term);
    const std::string voter(1, name);
    const auto change = edit == Edit::kAdd ? peer.AddVoter(voter, approved) : peer.RemoveVoter(voter, approved);
    auto receipt = peer.CheckChange(change);
    while (!receipt) {
      peer.Step();
      receipt = peer.CheckChange(change);
    }

    std::cout << receipt->group << ' ' << receipt->position.term << ' ' << receipt->position.index << std::endl;
  }
}

}  // namespace

int main(int argc, char** argv) {
  assert(argc == 6);
  const bool reopen = std::string_view(argv[1]) == "reopen";
  const bool leader = std::string_view(argv[2]) == "a";

  std::string sales;
  int count = 0;
  Peer::Options options{"registry", argv[2], argv[3], [&](quorumkit::raft::AppliedData order) {
                          sales += order.data;
                          ++count;
                        }};

  auto peer = Open(std::move(options), reopen);
  peer.Connect(argv[4], 500ms);

  uint64_t term = 0;
  if (leader) {
    while (!peer.GetStatus().leader_ready) {
      peer.Step();
    }

    term = peer.GetStatus().term;
    if (reopen) {
      Membership(peer, term);
      (void)peer.Propose(term, "Gus");
    } else {
      (void)peer.Propose(term, "Steve");
      Change(peer, term, Edit::kAdd, "bcde");
      (void)peer.Propose(term, "Shirley");
    }
  }

  while (count < (reopen ? 3 : 2)) {
    peer.Step();
  }

  std::cout << sales << std::endl;
  if (reopen) {
    return 0;
  }

  while (std::filesystem::exists(leader ? argv[1] : argv[5])) {
    peer.Step(50ms);
  }

  if (leader) {
    Change(peer, term, Edit::kRemove, "edcb");
    Membership(peer, term);
  }
}
