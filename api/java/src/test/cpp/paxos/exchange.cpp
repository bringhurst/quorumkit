#include "../exchange.hpp"

#include <array>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include "quorumkit/paxos/driver.hpp"
#include "quorumkit/paxos/fast/drawing.hpp"
#include "quorumkit/paxos/ring/unicast.hpp"

namespace {
namespace paxos = quorumkit::paxos;

// Which promise should a C++ owner make after Java closes the ledger?
// Take every second turn. Check the whole log before adding a new name.
// This fixture covers clean handoffs. It never cuts power during a write.
class Disk final : public paxos::Store {
 public:
  std::optional<std::string> Load() override {
    std::ifstream file("votes", std::ios::binary);
    file.exceptions(std::ios::badbit | std::ios::failbit);
    return std::string(std::istreambuf_iterator<char>{file}, {});
  }

  void Save(std::string image) override {
    std::ofstream file("next", std::ios::binary);
    file.exceptions(std::ios::badbit | std::ios::failbit);
    file.write(image.data(), image.size());
    file.close();
    std::filesystem::rename("next", "votes");
  }
};

// Java closes slot one with a name ending in a zero byte. Restore that
// prefix and replay a marker and another correction. Leave Java the next cut.
void Checkpoint() {
  paxos::DirectoryJournal disk("votes");
  auto peer = paxos::Driver::Reopen({"file", 0, {1, 1, 1}, "names/1"}, disk);
  const auto saved = peer.GetCheckpoint().value();
  assert(saved.cut == 1 && saved.state == std::string("羽") + '\0');

  const auto replay = peer.Prepare();
  const paxos::ReadBarrier ticket{"file", 2, 1};
  assert(replay.ready.size() == 2 && replay.ready[0].barrier == ticket);
  const auto& next = replay.ready[1];
  assert(next.slot == 3 && next.command == "Steve");
  peer.SaveCheckpoint({3, saved.state + next.command.value()});
  assert(peer.Submit("Gale").submitted == 4);
}

std::string Vote() {
  std::ifstream vote("vote", std::ios::binary);
  vote.exceptions(std::ios::badbit | std::ios::failbit);
  return std::string(std::istreambuf_iterator<char>{vote}, {});
}

void Reply(const std::string& bytes) {
  std::ofstream notice("notice", std::ios::binary);
  notice.exceptions(std::ios::badbit | std::ios::failbit);
  notice << bytes;
  notice.close();
}

// The Java voter and its journal have gone away. Verify the saved
// result for request 41. A separate C++ run makes both payments and
// sends back its own copy for the Java codec to check.
template <class Group>
void Fees(const Group& group) {
  constexpr auto instance = "district-2026";
  std::ifstream file("first", std::ios::binary);
  assert(file);
  const std::string bytes{std::istreambuf_iterator<char>{file}, {}};
  const auto first = paxos::CheckpointCopy::Read(group, instance, bytes);
  const std::string saved{41, 7, 7};
  assert(first.cut == 1 && first.results_from == 1 && first.state == saved);

  paxos::MemoryJournal disk;
  auto voter = paxos::Driver::Create(group, disk);
  (void)voter.Prepare();
  std::string state;
  int total = 0;
  for (const auto& fee : {std::string{41, 7}, std::string{42, 2}}) {
    auto step = voter.Submit(fee);
    assert(step.ready.size() == 1 && step.ready.front().command == fee);
    total += fee[1];
    state.append(fee).push_back(static_cast<char>(total));
    voter.SaveCheckpoint({step.ready.front().slot, state});
    if (step.submitted == 1) assert(voter.PinCheckpoint()->Encode(instance, 1) == bytes);
  }

  auto output = voter.PinCheckpoint(2)->Encode(instance, 1);
  std::ofstream second("second", std::ios::binary);
  second.exceptions(std::ios::badbit | std::ios::failbit);
  second.write(output.data(), output.size());
  second.close();
}

// A opens the fast round in Java. E hears the invitation in C++
// after a restart. Hand the last matching vote back to A.
void Fast() {
  Disk disk;
  auto e = paxos::fast::Drawing::Reopen({"鵝", 4, {5, 3, 3, 4}}, disk);
  assert(e.GetStatus().open == 0);
  assert(e.Receive(0, Vote()).outgoing.empty());
  assert(e.GetStatus().open == 1);
  const auto reply = e.Propose(1, std::string("羽") + '\0');
  assert(e.GetStatus().accepted == 1 && reply.outgoing.at(0).to == 0);
  Reply(reply.outgoing.front().bytes);
}

// B prepared with ABC in Java. E can complete column BE in C++.
void Grid(bool checkpoint) {
  paxos::DirectoryJournal disk("votes");
  paxos::FamilyOptions options{"鵝", 4, 6, {7, 56}, {9, 18, 36}};
  if (checkpoint) {
    options.checkpoint_format = "names/1";
  }

  auto e = paxos::Driver::Reopen(options, disk);
  const auto reply = e.Receive(1, Vote());
  assert(e.GetStatus().promised == 2 && reply.ready.empty());
  assert(reply.outgoing.at(0).to == 1);
  Reply(reply.outgoing.front().bytes);
}

// B promised a copy through slot one. The new checkpoint covers slot
// two. Restart loses the old pin. C needs a new promise to fetch a page.
void LostPage() {
  paxos::DirectoryJournal disk("votes");
  auto b = paxos::Driver::Reopen({"book", 1, {3, 2, 2}, "names/1"}, disk);
  const auto copy = b.GetCheckpoint().value();
  assert(copy.cut == 2 && copy.state == std::string(65537, 'x'));
  assert(b.GetStatus().promised == 3);
  assert(b.Receive(2, Vote()).outgoing.empty());

  (void)b.Prepare();
  assert(b.GetStatus().promised == 5);
}

// Java saved B's promise on ABC. Take A's packet, save the second
// vote in C++ and leave the announcement for C to relay in Java.
void Ring() {
  Disk disk;
  auto b = paxos::ring::Unicast::Reopen({"book", 1, 3}, disk);
  assert(b.GetStatus().pinned.ballot == 1 && b.GetStatus().accepted == 0);
  const auto won = b.Receive(0, Vote());
  assert(won.ready.at(0).command == std::string("羽") + '\0');
  assert(won.outgoing.at(0).to == 2);

  Reply(won.outgoing.front().bytes);
}

void Exchange(std::size_t turn) {
  const std::array<std::string, 4> names{"Steve", "", "羽", "Shirley"};
  paxos::DirectoryJournal disk("votes");
  auto peer = paxos::Driver::Reopen({"drawing", 0, {1, 1, 1}}, disk);
  assert(peer.GetStatus().promised == turn);

  const auto replay = peer.Prepare();
  assert(peer.GetStatus().ballot == turn + 1);
  assert(replay.ready.size() == turn);
  for (std::size_t i = 0; i < turn; ++i) {
    assert(replay.ready[i].slot == i + 1);
    assert(replay.ready[i].command == names.at(i));
  }

  const auto decision = peer.Submit(names.at(turn));
  assert(decision.ready.size() == 1);
  assert(decision.ready.front().slot == turn + 1);
  assert(decision.ready.front().command == names.at(turn));
}

}  // namespace

int main(int argc, char** argv) {
  assert(argc == 2);
  if (std::string_view(argv[1]) == "fees") {
    Fees(paxos::Options{"fees", 0, {1, 1, 1}, "fees/1"});
  } else if (std::string_view(argv[1]) == "fees-sets") {
    Fees(paxos::FamilyOptions{"fees", 0, 1, {1}, {1}, "fees/1"});
  } else if (std::string_view(argv[1]) == "ring") {
    quorumkit::test::WithLock("votes.lock", false, Ring);
  } else if (std::string_view(argv[1]) == "fast") {
    quorumkit::test::WithLock("votes.lock", false, Fast);
  } else if (std::string_view(argv[1]) == "grid") {
    Grid(false);
  } else if (std::string_view(argv[1]) == "grid-checkpoint") {
    Grid(true);
  } else if (std::string_view(argv[1]) == "lost-page") {
    LostPage();
  } else if (std::string_view(argv[1]) == "checkpoint") {
    Checkpoint();
  } else if (std::string_view(argv[1]) == "drawing-locked") {
    quorumkit::test::WithLock("votes.lock", true, [] {});
  } else if (std::string_view(argv[1]) == "locked") {
    try {
      paxos::DirectoryJournal disk("votes");
      assert(false);
    } catch (const std::system_error& error) {
      assert(error.code() == std::errc::operation_would_block);
    }
  } else {
    Exchange(std::stoull(argv[1]));
  }
}
