#include "../exchange.hpp"

#include <array>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>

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
  quorumkit::test::TakeTurn("votes.lock", argv[1], Exchange);
}
