// Publish a synthetic fee book at a second directory. The verifier
// starts in a new process with only that directory and the inventory.
#include <array>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <iostream>

#include "receipt.hpp"

namespace {

namespace fs = std::filesystem;
namespace backup = quorumkit::backup;
using namespace std::chrono_literals;

// This fixture uses a public test key. Never use it for a real backup.
constexpr std::array<unsigned char, 32> kExample{1, 41, 42};
const backup::Protection kKey{"example", kExample};
const backup::Source kSource{"registry-2026", "morning", "fees", "receipts/1", 3};
const backup::Budget kBudget{256 * 1024 * 1024, 64 * 1024 * 1024};

void Check(const quorumkit::raft::peer::ImageView& image) {
  assert(image.snapshot.position.term == 2 && image.snapshot.position.index == 3);
  assert(image.snapshot.voters.peers == std::vector<std::string>{"a"} && image.snapshot.voters.old_peers.empty());
  // Row count, then request number, fee and original result in order.
  assert(image.state == std::string_view("\x02\x29\x07\x07\x2a\x02\x09", 7));
}

}  // namespace

int main(int argc, char** argv) {
  assert(argc == 3);
  const fs::path root(argv[2]);
  const auto spool = root / "queue";
  const backup::Inventory inventory{root / "inventory", "west", kSource.instance};
  const backup::Deadline deadline{backup::Deadline::Clock::now() + 10s};
  auto site = backup::Directory(root / "site");
  if (std::string_view(argv[1]) == "publish") {
    const auto plan = backup::Prepare(spool, kSource, kBudget, 1000, kKey, deadline);
    backup::Upload(spool, plan, kKey, {"west", *site, kBudget}, deadline);
    auto saved = inventory.Confirm(plan, kKey, *site, deadline, Check);
    assert(saved.plan.cut.index == 3);
    return 0;
  }

  assert(std::string_view(argv[1]) == "verify" && !fs::exists(spool) && !fs::exists(root / "voter"));
  const auto receipt = inventory.Find(kSource.job);
  assert(receipt && receipt->plan.source.group == kSource.group && receipt->plan.source.format == kSource.format);
  const auto image = backup::Verify(receipt->plan, kKey, *site, deadline);
  Check(image.view);
  // Only application bytes cross this pipe. No voter identity or vote
  // reaches the offline application reader.
  std::cout << image.view.state;
}
