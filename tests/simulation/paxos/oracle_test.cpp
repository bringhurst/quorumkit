#include "oracle.hpp"

#include <cassert>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../cpp/paxos/notebook.hpp"

namespace quorumkit::paxos::test {
namespace {

// Can the driver and the checker make the same mistake? Spell out the
// record for peer zero of group g. Both votes belong to ballot one.
// Steve occupies slot one. An empty order occupies slot two.
constexpr char kImage[] =
    "\0\0\0\012PaxosDisk1"
    "\0\0\0\1g"
    "\0\0\0\0\0\0\0\1"  // Size, prepare and accept counts.
    "\0\0\0\0\0\0\0\1"
    "\0\0\0\0\0\0\0\1"
    "\0\0\0\0\0\0\0\0"  // Peer.
    "\0\0\0\0\0\0\0\1"  // Promise.
    "\0\0\0\2"
    "\0\0\0\0\0\0\0\1"
    "\0\0\0\0\0\0\0\1"
    "\1\0\0\0\5Steve"
    "\0\0\0\0\0\0\0\2"
    "\0\0\0\0\0\0\0\1"
    "\1\0\0\0\0";

const Options kOptions{"g", 0, {1, 1, 1}};

template <class Action>
void Reject(std::string_view problem, Action action) {
  try {
    action();
    assert(false);
  } catch (const std::runtime_error& error) {
    assert(error.what() == problem);
  }
}

void GoldenImage() {
  const std::string golden(kImage, sizeof(kImage) - 1);
  const auto disk = Reference::Image(kOptions, golden);
  assert(disk.promised == 1 && disk.accepted.size() == 2);
  assert(disk.accepted.at(1).command == "Steve");
  assert(disk.accepted.at(2).command == "");

  Notebook saved;
  auto shop = Driver::Create(kOptions, saved);
  (void)shop.Prepare();
  (void)shop.Submit("Steve");
  (void)shop.Submit("");
  assert(saved.image == golden);

  // Replace the final command flag and omit the length. This is a hole.
  const auto skip = golden.substr(0, golden.size() - 5) + '\0';
  assert(!Reference::Image(kOptions, skip).accepted.at(2).command);
  Notebook with_hole;
  with_hole.image = skip;
  auto recovered = Driver::Reopen(kOptions, with_hole);
  const auto step = recovered.Prepare();
  assert(step.ready.size() == 2 && !step.ready.at(1).command);
  Reject("Short Paxos record", [&] { Reference::Image(kOptions, skip.substr(0, skip.size() - 1)); });
  Reject("Trailing data in Paxos record", [&] { Reference::Image(kOptions, golden + '\0'); });
}

void ForgetAChoice() {
  std::vector<std::string> writes;
  Notebook disk;
  auto shop = Driver::Create(kOptions, disk);
  disk.publish = [&](std::string image) { writes.push_back(std::move(image)); };
  (void)shop.Prepare();
  const auto sale = shop.Submit("Steve");
  (void)shop.Prepare();
  assert(writes.size() == 4);

  Oracle oracle;
  oracle.Offered("Steve");
  oracle.Offered("Frank");
  oracle.Saved(kOptions, writes[0]);
  Reject("Application ran before a quorum saved the command", [&] { oracle.Delivered(sale.ready.at(0), 0); });
  oracle.Saved(kOptions, writes[1]);
  oracle.Delivered(sale.ready.at(0), 0);

  auto missing = writes[0];
  missing[missing.size() - 5] = 2;  // New promise, empty vote table.
  Reject("Disk forgot a slot", [&] { oracle.Saved(kOptions, missing); });
  oracle.Saved(kOptions, writes[2]);

  auto wrong = writes[3];
  wrong.replace(wrong.find("Steve"), 5, "Frank");
  Reject("Proposal ignored the highest reported vote", [&] { oracle.Saved(kOptions, wrong); });
  oracle.Saved(kOptions, writes[3]);
  assert(oracle.LastChoice() == 1);
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::GoldenImage();
  quorumkit::paxos::test::ForgetAChoice();
}
