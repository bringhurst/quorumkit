#include <cassert>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

#include "notebook.hpp"
#include "records.hpp"

namespace quorumkit::paxos::test {
namespace {

// The store reports an error while saving Ada's receipt. Did the
// replacement reach disk? Restart on either side of publication. Steve's
// marker in slot two must survive both crashes with its original ballot.
const Options kOne{"moon", 0, {1, 1, 1}, "till/1"};
const Options kFull{"moon", 0, kOne.quorum};

void PowerCut(bool renamed) {
  Notebook disk;
  const std::string receipt("Ada\0", 4);
  const ReadBarrier ticket{"moon", 2, 1};
  {
    auto seller = Driver::Create(kOne, disk);
    assert(!seller.GetCheckpoint());
    (void)seller.Prepare();
    assert(seller.Submit("Ada").ready.at(0).slot == 1);
    assert(seller.BeginReadBarrier().started_read == ticket);
    assert(seller.Submit("").ready.at(0).slot == 3);

    disk.publish = [&](std::string replacement) {
      Reject<Stopped>([&] { (void)seller.GetCheckpoint(); });
      const auto before = RecoverGeneration(kOne, "till/1", *disk.image);
      const auto after = RecoverGeneration(kOne, "till/1", replacement);
      assert(before.number == 5 && after.number == 6);
      assert(before.suffix.accepted.size() == 3 && after.suffix.accepted.size() == 2);
      assert(after.checkpoint.cut == 1 && after.checkpoint.state == receipt);
      assert(after.suffix.promised == 1 && after.suffix.accepted.begin()->first == 2);
      if (renamed) {
        disk.image = std::move(replacement);
      }
      throw std::runtime_error("power cut");
    };
    Reject<std::runtime_error>([&] { seller.SaveCheckpoint({1, receipt}); });
    Reject<Stopped>([&] { (void)seller.Retry(); });
    disk.publish = {};
  }

  auto back = Driver::Reopen(kOne, disk);
  assert(back.GetStatus().promised == 1 && back.GetStatus().cut == (renamed ? 1 : 0));
  assert(back.GetCheckpoint().has_value() == renamed);
  if (renamed) {
    assert(back.GetCheckpoint()->state == receipt);
  }

  const auto step = back.Prepare();
  assert(back.GetStatus().ballot == 2 && !step.restored);
  assert(step.ready.size() == (renamed ? 2 : 3));
  if (!renamed) {
    assert(step.ready.front().command == "Ada");
  }
  assert(step.ready.at(step.ready.size() - 2).barrier == ticket);
  assert(step.ready.back().command == "");
  back.SaveCheckpoint({3, "complete"});
  assert(back.Submit("Bo").submitted == 4);
}

void Bootstrap() {
  Notebook disk;
  for (const auto& format : {std::string(), std::string(kMaxFormatBytes + 1, 'f')}) {
    Reject<std::invalid_argument>([&] { (void)Driver::Create({"moon", 0, kOne.quorum, format}, disk); });
    assert(!disk.image);
  }

  {
    auto seller = Driver::Create(kOne, disk);
    (void)seller.Prepare();
    (void)seller.Submit("Ada");
    seller.SaveCheckpoint({1, ""});
    (void)seller.Submit("Bo");
    const auto image = disk.image;
    Reject<std::invalid_argument>([&] { seller.SaveCheckpoint({1, ""}); });
    Reject<std::invalid_argument>([&] { seller.SaveCheckpoint({0, ""}); });
    Reject<std::invalid_argument>([&] { seller.SaveCheckpoint({3, ""}); });
    Reject<std::invalid_argument>([&] { seller.SaveCheckpoint({2, std::string(kMaxStateBytes + 1, 'x')}); });
    assert(disk.image == image && seller.GetStatus().cut == 1);
  }

  Reject<std::runtime_error>([&] { (void)Driver::Reopen(kFull, disk); });
  Reject<std::runtime_error>([&] { (void)Driver::Reopen({"moon", 0, kOne.quorum, "till/2"}, disk); });
  disk.image->back() ^= 1;
  Reject<std::runtime_error>([&] { (void)Driver::Reopen(kOne, disk); });

  Notebook old;
  {
    auto seller = Driver::Create(kFull, old);
    (void)seller.Prepare();
    (void)seller.Submit("Ada");
    Reject<std::invalid_argument>([&] { seller.SaveCheckpoint({1, "Ada"}); });
  }
  Reject<std::runtime_error>([&] { (void)Driver::Reopen(kOne, old); });
}

void LastGeneration() {
  Notebook disk;
  disk.image = EncodeGeneration(kOne, "till/1", UINT64_MAX - 1, {1, "Ada"}, {1, {}});
  auto seller = Driver::Reopen(kOne, disk);
  (void)seller.Prepare();
  const auto last = disk.image;
  Reject<std::overflow_error>([&] { (void)seller.Submit("Bo"); });
  Reject<Stopped>([&] { (void)seller.GetStatus(); });
  assert(last == disk.image);
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::PowerCut(false);
  quorumkit::paxos::test::PowerCut(true);
  quorumkit::paxos::test::Bootstrap();
  quorumkit::paxos::test::LastGeneration();
}
