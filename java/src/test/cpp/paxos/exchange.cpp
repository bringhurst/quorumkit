#include "../exchange.hpp"

#include <array>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

#include "quorumkit/paxos/driver.hpp"

namespace {
namespace paxos = quorumkit::paxos;

// Which promise should a C++ owner make after Java closes the shop?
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
// prefix and replay a marker and one more order. Leave Java the next cut.
void Checkpoint() {
  Disk disk;
  auto peer = paxos::Driver::Reopen({"club", 0, {1, 1, 1}, "names/1"}, disk);
  const auto saved = peer.GetCheckpoint().value();
  assert(saved.cut == 1 && saved.state == std::string("星") + '\0');

  const auto replay = peer.Prepare();
  const paxos::ReadBarrier ticket{"club", 2, 1};
  assert(replay.ready.size() == 2 && replay.ready[0].barrier == ticket);
  const auto& next = replay.ready[1];
  assert(next.slot == 3 && next.command == "Steve");
  peer.SaveCheckpoint({3, saved.state + next.command.value()});
  assert(peer.Submit("Moon").submitted == 4);
}

void Exchange(std::size_t turn) {
  const std::array<std::string, 4> names{"Steve", "", "星", "Shirley"};
  Disk disk;
  auto peer = paxos::Driver::Reopen({"drawing", 0, {1, 1, 1}}, disk);
  assert(peer.GetStatus().promised == turn);

  const auto replay = peer.Prepare();
  assert(peer.GetStatus().ballot == turn + 1);
  assert(replay.ready.size() == turn);
  for (std::size_t i = 0; i < turn; ++i) {
    assert(replay.ready[i].slot == i + 1);
    assert(replay.ready[i].command == names.at(i));
  }

  const auto sale = peer.Submit(names.at(turn));
  assert(sale.ready.size() == 1);
  assert(sale.ready.front().slot == turn + 1);
  assert(sale.ready.front().command == names.at(turn));
}

}  // namespace

int main(int argc, char** argv) {
  assert(argc == 2);
  if (std::string_view(argv[1]) == "checkpoint") {
    quorumkit::test::WithLock("votes.lock", false, Checkpoint);
  } else {
    quorumkit::test::TakeTurn("votes.lock", argv[1], Exchange);
  }
}
