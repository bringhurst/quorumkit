#include <cassert>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "batch.hpp"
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

    disk.publish = [&](Journal::Update replacement) {
      Reject<Stopped>([&] { (void)seller.GetCheckpoint(); });
      assert(replacement.StartsBase());

      const auto& saved = *disk.image;
      auto base = RecoverGeneration(kOne, "till/1", saved.base);
      const auto before = journal::Replay(kOne, std::move(base), saved.cursor.sequence, saved.segment);
      const auto after = RecoverGeneration(kOne, "till/1", replacement.data);
      assert(before.number == 5 && after.number == 6);
      assert(before.suffix.accepted.size() == 3 && after.suffix.accepted.size() == 2);
      assert(after.checkpoint.cut == 1 && after.checkpoint.state == receipt);
      assert(after.suffix.promised == 1 && after.suffix.accepted.begin()->first == 2);
      if (renamed) {
        disk.Commit(std::move(replacement));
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
  disk.image->base.back() ^= 1;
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

// Did B's vote reach disk before the power failed? A repeats the same
// accept after restart. Count the saves required to release the reply.
void LostReply(bool renamed, bool compact) {
  const Options a{"moon", 0, {3, 2, 2}, compact ? kOne.checkpoint_format : std::nullopt};
  const Options b{"moon", 1, a.quorum, a.checkpoint_format};
  const auto format = a.checkpoint_format.value_or("");
  Notebook first, second;
  auto seller = Driver::Create(a, first);
  Step order;
  {
    auto voter = Driver::Create(b, second);
    const auto reply = voter.Receive(0, To(seller.Prepare(), 1));
    (void)seller.Receive(1, To(reply, 0));
    order = seller.Submit("Steve");

    second.publish = [&](Journal::Update update) {
      assert(!update.StartsBase());
      if (renamed) {
        second.Commit(std::move(update));
      }
      throw std::runtime_error("power cut");
    };
    Reject<std::runtime_error>([&] { (void)voter.Receive(0, To(order, 1)); });
    Reject<Stopped>([&] { (void)voter.Receive(0, To(order, 1)); });
  }

  size_t saves = 0;
  second.publish = [&](Journal::Update update) {
    assert(!update.StartsBase());
    ++saves;
    second.Commit(std::move(update));
  };
  auto back = Driver::Reopen(b, second);
  const auto reply = back.Receive(0, To(order, 1));
  const auto copy = back.Receive(0, To(order, 1));
  assert(To(reply, 0) == To(copy, 0));
  assert(saves == (renamed ? 0 : 1));
  assert(seller.Receive(1, To(copy, 0)).ready.at(0).command == "Steve");

  // Neither a new value nor a marker can reuse the ballot in this slot.
  for (const Entry& entry : {Entry{"Shirley"}, Entry{Marker{1}}}) {
    const auto conflict = EncodeMessage(a, {Kind::kAccept, 1, 1, entry}, format);
    assert(back.Receive(0, conflict).outgoing.empty());
  }
  assert(saves == (renamed ? 0 : 1));

  // A higher promise blocks the old accept. Voting for the same name
  // at the higher ballot takes a new save.
  saves = 0;
  const auto report = back.Receive(0, To(seller.Prepare(), 1));
  const auto later = seller.Receive(1, To(report, 0));
  const auto reject = back.Receive(0, To(order, 1));
  assert(To(reject, 0) == EncodeMessage(b, {Kind::kPreempted, 4}, format));
  assert(saves == 1);

  const auto fresh = back.Receive(0, To(later, 1));
  assert(To(fresh, 0) == EncodeMessage(b, {Kind::kAccepted, 4, 1}, format));
  assert(saves == 2);
}

void LastGeneration() {
  Notebook disk;
  disk.Seed(UINT64_MAX - 1, EncodeGeneration(kOne, "till/1", UINT64_MAX - 1, {1, "Ada"}, {1, {}}));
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
  for (bool compact : {false, true}) {
    quorumkit::paxos::test::LostReply(false, compact);
    quorumkit::paxos::test::LostReply(true, compact);
  }
}
