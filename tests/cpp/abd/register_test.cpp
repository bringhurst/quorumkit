#include "quorumkit/abd/register.hpp"

#include <cassert>
#include <functional>
#include <stdexcept>
#include <utility>

namespace quorumkit::abd::test {
namespace {

// Only A has Steve when Alice loses power. Bob asks A and B. If we take A
// offline before Bob gets his receipt, will Carol find Steve at B or C?
struct Disk : Store {
  std::optional<Image> image;
  std::function<void()> before;
  std::function<void()> after;

  std::optional<Image> Load() override { return image; }

  void Save(Image next) override {
    assert(next.generation == (image ? image->generation + 1 : 1));
    if (before) {
      before();
    }
    image = std::move(next);
    if (after) {
      after();
    }
  }
};

Options Board(Peer peer) { return {"sign", peer, 3, 0, "Gale"}; }

std::string To(const Step& step, Peer peer) {
  for (const auto& packet : step.outgoing) {
    if (packet.to == peer) {
      return packet.bytes;
    }
  }
  throw std::logic_error("Missing packet");
}

void Silent(const Step& step) { assert(!step.started && !step.completed && step.outgoing.empty()); }

template <class Error, class Action>
void Reject(Action action) {
  try {
    action();
    assert(false);
  } catch (const Error&) {
  }
}

void InterruptedWrite() {
  Disk a;
  Disk b;
  Disk c;
  auto bob = Register::Create(Board(1), b);
  auto carol = Register::Create(Board(2), c);
  const auto query = bob.BeginRead();
  assert(query.started && !query.completed && query.outgoing.size() == 2);
  assert(bob.GetStatus().pending == query.started && bob.GetStatus().phase == Phase::kQuery);
  assert(To(query, 0) == To(bob.Retry(), 0));
  Reject<Busy>([&] { (void)bob.BeginRead(); });

  Step copy;
  {
    auto alice = Register::Create(Board(0), a);
    const auto update = alice.BeginWrite("Steve");
    assert(!update.completed && update.started && a.image->generation == 2);
    const auto report = alice.Receive(1, To(query, 0));
    assert(alice.GetStatus().pending == update.started);
    copy = bob.Receive(0, To(report, 1));
    assert(!copy.completed && bob.GetStatus().phase == Phase::kCopy);
    Silent(bob.Receive(0, To(report, 1)));
  }

  assert(To(copy, 2) == To(bob.Retry(), 2));
  const auto ack = carol.Receive(1, To(copy, 2));
  assert(c.image->generation == 2);
  const auto answer = bob.Receive(2, To(ack, 1));
  const auto& name = std::get<ReadResult>(*answer.completed);
  assert(name.request == *query.started && name.value == "Steve" && name.tag == (Tag{1, 0}));
  Silent(bob.Receive(2, To(ack, 1)));
  Silent(bob.Retry());
  Reject<NotWriter>([&] { (void)bob.BeginWrite("Shirley"); });

  const auto read = carol.BeginRead();
  const auto report = bob.Receive(2, To(read, 1));
  const auto again = carol.Receive(1, To(report, 2));
  const auto saved = bob.Receive(2, To(again, 1));
  const auto result = carol.Receive(1, To(saved, 2));
  assert(std::get<ReadResult>(*result.completed).value == "Steve");
}

void FrozenAnswer() {
  Disk a;
  Disk b;
  auto alice = Register::Create(Board(0), a);
  auto bob = Register::Create(Board(1), b);
  const auto first = alice.BeginWrite("Steve");
  const auto saved = bob.Receive(0, To(first, 1));
  assert(alice.Receive(1, To(saved, 0)).completed);

  const auto query = bob.BeginRead();
  const auto report = alice.Receive(1, To(query, 0));
  const auto copy = bob.Receive(0, To(report, 1));
  const auto second = alice.BeginWrite("Shirley");
  const auto later = bob.Receive(0, To(second, 1));
  assert(alice.Receive(1, To(later, 0)).completed);
  assert(To(bob.Retry(), 0) == To(copy, 0));

  // Both disks have moved on. A can acknowledge Bob's earlier pair.
  const auto ack = alice.Receive(1, To(copy, 0));
  const auto done = bob.Receive(0, To(ack, 1));
  assert(std::get<ReadResult>(*done.completed).value == "Steve");
  assert(bob.GetStatus().local.counter == 2);
}

void DelayedCopy() {
  Disk a;
  Disk b;
  auto bob = Register::Create(Board(1), b);
  Step first;
  {
    auto alice = Register::Create(Board(0), a);
    first = alice.BeginWrite("Steve");
  }

  auto alice = Register::Reopen(Board(0), a);
  const auto second = alice.BeginWrite("Shirley");
  assert(first.started->sequence + 1 == second.started->sequence);
  const auto ack = bob.Receive(0, To(second, 1));
  const auto old_ack = bob.Receive(0, To(first, 1));
  assert(old_ack.outgoing.size() == 1 && bob.GetStatus().local.counter == 2 && b.image->generation == 2);
  Silent(alice.Receive(1, To(old_ack, 0)));
  const auto done = alice.Receive(1, To(ack, 0));
  const auto receipt = std::get<WriteReceipt>(*done.completed);
  assert(receipt.tag.counter == 2 && receipt.request == *second.started);
}

void OneDoor() {
  Disk disk;
  const Options options{"door", 0, 1, 0, "Gale"};
  Reject<std::runtime_error>([&] { Register::Reopen(options, disk); });
  {
    auto peer = Register::Create(options, disk);
    Reject<std::logic_error>([&] { Register::Reopen(options, disk); });
    disk.before = [&] { Reject<std::logic_error>([&] { (void)peer.BeginRead(); }); };
    Reject<std::length_error>([&] { (void)peer.BeginWrite(std::string(kMaxValue + 1, 'x')); });
    const auto first = peer.BeginWrite("");
    assert(first.started->sequence == 1 && first.outgoing.empty());
    assert(std::get<WriteReceipt>(*first.completed).request == *first.started);
    const auto read = peer.BeginRead();
    assert(std::get<ReadResult>(*read.completed).value.empty());
    assert(disk.image->generation == 3);
    disk.before = {};
  }

  Reject<std::logic_error>([&] { Register::Create(options, disk); });
  auto peer = Register::Reopen(options, disk);
  const auto read = peer.BeginRead();
  assert(read.started->sequence == 3 && std::get<ReadResult>(*read.completed).value.empty());
  const std::string binary(kMaxValue, '\0');
  assert(peer.BeginWrite(binary).completed);
  assert(std::get<ReadResult>(*peer.BeginRead().completed).value == binary);
}

void FailedSave(bool published) {
  Disk disk;
  {
    auto peer = Register::Create(Board(0), disk);
    (published ? disk.after : disk.before) = [] { throw std::runtime_error("power cut"); };
    Reject<std::runtime_error>([&] { (void)peer.BeginWrite("Steve"); });
    Reject<std::logic_error>([&] { (void)peer.Retry(); });
    Reject<std::logic_error>([&] { (void)peer.GetStatus(); });
  }

  disk.before = {};
  disk.after = {};
  auto peer = Register::Reopen(Board(0), disk);
  assert(!peer.GetStatus().pending);
  const auto next = peer.BeginWrite("Shirley");
  const uint64_t expected = published ? 2 : 1;
  assert(next.started->sequence == expected && peer.GetStatus().local.counter == expected);
}

void CheckIdentity() {
  Disk disk;
  auto options = Board(0);
  {
    auto peer = Register::Create(options, disk);
    (void)peer.BeginWrite("Steve");
  }
  for (const auto& foreign : {Board(1), Options{"other", 0, 3, 0, "Gale"}, Options{"sign", 0, 3, 1, "Gale"},
                              Options{"sign", 0, 3, 0, "Glen"}, Options{"sign", 0, 3, 0, "Gale", "utf8"}}) {
    Reject<std::runtime_error>([&] { Register::Reopen(foreign, disk); });
  }

  const auto image = *disk.image;
  ++disk.image->generation;
  Reject<std::runtime_error>([&] { Register::Reopen(options, disk); });
  for (size_t i = 0; i < image.bytes.size(); ++i) {
    disk.image = image;
    disk.image->bytes[i] ^= 1;
    Reject<std::runtime_error>([&] { Register::Reopen(options, disk); });
    disk.image->bytes.resize(i);
    Reject<std::runtime_error>([&] { Register::Reopen(options, disk); });
  }
  disk.image = image;
  auto peer = Register::Reopen(options, disk);
  assert(peer.GetStatus().local.counter == 1);
}

void WriterPolicy() {
  Disk a;
  Disk b;
  Disk c;
  const Options multi{"sign", 1, 3, std::nullopt, "Gale"};

  // Only nullopt selects the multi-writer policy. Reject a peer number
  // that would turn into that policy at the C boundary.
  Reject<std::invalid_argument>([&] { Register::Create({"sign", 1, 3, UINT64_MAX, "Gale"}, b); });
  assert(!b.image);

  {
    auto single = Register::Create(Board(0), a);
    auto writer = Register::Create(multi, b);
    Silent(writer.Receive(0, To(single.BeginWrite("Steve"), 1)));
    const auto query = writer.BeginWrite("Shirley");
    Silent(single.Receive(1, To(query, 0)));
    assert(writer.GetStatus().phase == Phase::kQuery);
    assert(To(query, 0) == To(writer.Retry(), 0));
  }

  Reject<std::runtime_error>([&] { Register::Reopen(Board(1), b); });
  Reject<std::runtime_error>([&] { Register::Reopen({"sign", 0, 3, std::nullopt, "Gale"}, a); });

  auto alone = Register::Create({"door", 0, 1, std::nullopt, "Gale"}, c);
  const auto step = alone.BeginWrite("");
  assert(std::get<WriteReceipt>(step.completed.value()).tag == (Tag{1, 0}));
  assert(step.outgoing.empty() && c.image->generation == 2);
  assert(std::get<ReadResult>(alone.BeginRead().completed.value()).value.empty());
}

void LostReservation() {
  Disk a;
  Disk b;
  const Options options{"sign", 0, 3, std::nullopt, "Gale"};
  auto bob = Register::Create({"sign", 1, 3, std::nullopt, "Gale"}, b);
  Image old;
  {
    auto alice = Register::Create(options, a);
    old = *a.image;
    const auto query = alice.BeginWrite("Steve");
    const auto report = bob.Receive(0, To(query, 1));
    const auto copy = alice.Receive(1, To(report, 0));
    (void)bob.Receive(0, To(copy, 1));
  }

  // The host restored an intact old image. Bob has proof that a later
  // reservation existed. Stop before sending another name under it.
  a.image = old;
  auto alice = Register::Reopen(options, a);
  const auto query = alice.BeginWrite("Shirley");
  const auto report = bob.Receive(0, To(query, 1));
  Reject<std::runtime_error>([&] { (void)alice.Receive(1, To(report, 0)); });
  Reject<std::logic_error>([&] { (void)alice.Retry(); });
}

void Packets() {
  Disk a;
  Disk b;
  auto alice = Register::Create(Board(0), a);
  auto bob = Register::Create(Board(1), b);
  const auto packet = To(alice.BeginWrite("Steve"), 1);
  Silent(bob.Receive(2, packet));
  Silent(bob.Receive(1, packet));
  Silent(bob.Receive(3, packet));
  Silent(bob.Receive(0, packet + 'x'));
  for (size_t i = 0; i < packet.size(); ++i) {
    Silent(bob.Receive(0, packet.substr(0, i)));
  }
  assert(b.image->generation == 1);

  assert(bob.Receive(0, packet).outgoing.size() == 1);
  auto conflict = packet;
  conflict.back() = 'x';
  Reject<std::runtime_error>([&] { (void)bob.Receive(0, conflict); });
  Reject<std::logic_error>([&] { (void)bob.BeginRead(); });
  assert(b.image->generation == 2);
}

}  // namespace
}  // namespace quorumkit::abd::test

int main() {
  using namespace quorumkit::abd::test;
  InterruptedWrite();
  FrozenAnswer();
  DelayedCopy();
  OneDoor();
  FailedSave(false);
  FailedSave(true);
  CheckIdentity();
  WriterPolicy();
  LostReservation();
  Packets();
}
