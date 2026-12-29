#include <unistd.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>

#include "notebook.hpp"

namespace quorumkit::paxos::test {
namespace {

// A and B chose Steve in slot 1. B lost power and A went home. Can C
// put Shirley in the same slot? Run the same packets twice. On the second
// run give B the publication from just before its vote. That file has
// a valid checksum. See Paxos Made Simple, sections 2.2 and 2.5.
namespace fs = std::filesystem;

void Correction(auto group, bool rollback) {
  auto home = (fs::temp_directory_path() / "qk-vote.XXXXXX").string();
  assert(mkdtemp(home.data()));
  const fs::path current = fs::path(home) / "current";
  const fs::path earlier = fs::path(home) / "earlier";

  MemoryJournal first;
  MemoryJournal third;
  auto c = Driver::Create(group(2), third);
  {
    DirectoryJournal second(home);
    auto a = Driver::Create(group(0), first);
    auto b = Driver::Create(group(1), second);
    const auto promise = b.Receive(0, To(a.Prepare(), 1));
    (void)a.Receive(1, To(promise, 0));
    const auto proposal = a.Submit("Steve");
    assert(proposal.submitted == 1 && proposal.ready.empty());

    fs::copy_file(current, earlier);
    const auto vote = b.Receive(0, To(proposal, 1));
    const auto choice = a.Receive(1, To(vote, 0));
    assert(choice.ready.size() == 1);
    assert(choice.ready.front().slot == 1 && choice.ready.front().command == "Steve");
  }

  if (rollback) {
    fs::rename(earlier, current);
  }

  {
    DirectoryJournal second(home);
    auto b = Driver::Reopen(group(1), second);
    const auto promise = b.Receive(2, To(c.Prepare(), 1));
    const auto recovery = c.Receive(1, To(promise, 2));
    if (!recovery.outgoing.empty()) {
      const auto vote = b.Receive(2, To(recovery, 1));
      const auto choice = c.Receive(1, To(vote, 2));
      assert(choice.ready.size() == 1);
      assert(choice.ready.front().slot == 1 && choice.ready.front().command == "Steve");
    }

    const auto proposal = c.Submit("Shirley");
    const auto vote = b.Receive(2, To(proposal, 1));
    const auto choice = c.Receive(1, To(vote, 2));
    assert(choice.ready.size() == 1 && choice.ready.front().command == "Shirley");
    assert(choice.ready.front().slot == (rollback ? 1 : 2));
  }
  fs::remove_all(home);
}

void BothPolicies() {
  for (bool checkpoint : {false, true}) {
    const auto format = checkpoint ? std::optional<std::string>("till/1") : std::nullopt;
    for (bool rollback : {false, true}) {
      Correction([&](Peer peer) { return Options{"fees", peer, {3, 2, 2}, format}; }, rollback);
      Correction([&](Peer peer) { return FamilyOptions{"fees", peer, 3, {3, 5, 6}, {3, 5, 6}, format}; }, rollback);
    }
  }
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::BothPolicies();
  std::cout << "Published vote: Steve in 1, Shirley in 2\nRolled back: Steve and Shirley in 1\n";
}
