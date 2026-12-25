#include "quorumkit/abd/register.hpp"

#include <cassert>
#include <functional>
#include <stdexcept>
#include <utility>

namespace quorumkit::abd::test {
namespace {

// Only A has Steve when Ada loses power. Bo asks A and B. If we take A
// offline before Bo gets his receipt, will Charlie find Steve at B or C?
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

Options Shop(Peer peer) { return {"sign", peer, 3, 0, "Moon"}; }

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
  auto bo = Register::Create(Shop(1), b);
  auto charlie = Register::Create(Shop(2), c);
  const auto query = bo.BeginRead();
  assert(query.started && !query.completed && query.outgoing.size() == 2);
  assert(bo.GetStatus().pending == query.started && bo.GetStatus().phase == Phase::kQuery);
  assert(To(query, 0) == To(bo.Retry(), 0));
  Reject<std::logic_error>([&] { (void)bo.BeginRead(); });

  Step copy;
  {
    auto ada = Register::Create(Shop(0), a);
    const auto sale = ada.BeginWrite("Steve");
    assert(!sale.completed && sale.started && a.image->generation == 2);
    const auto report = ada.Receive(1, To(query, 0));
    assert(ada.GetStatus().pending == sale.started);
    copy = bo.Receive(0, To(report, 1));
    assert(!copy.completed && bo.GetStatus().phase == Phase::kCopy);
    Silent(bo.Receive(0, To(report, 1)));
  }

  assert(To(copy, 2) == To(bo.Retry(), 2));
  const auto ack = charlie.Receive(1, To(copy, 2));
  assert(c.image->generation == 2);
  const auto answer = bo.Receive(2, To(ack, 1));
  const auto& name = std::get<ReadResult>(*answer.completed);
  assert(name.request == *query.started && name.value == "Steve" && name.tag == (Tag{1, 0}));
  Silent(bo.Receive(2, To(ack, 1)));
  Silent(bo.Retry());
  Reject<std::logic_error>([&] { (void)bo.BeginWrite("Shirley"); });

  const auto read = charlie.BeginRead();
  const auto report = bo.Receive(2, To(read, 1));
  const auto again = charlie.Receive(1, To(report, 2));
  const auto saved = bo.Receive(2, To(again, 1));
  const auto result = charlie.Receive(1, To(saved, 2));
  assert(std::get<ReadResult>(*result.completed).value == "Steve");
}

void FrozenAnswer() {
  Disk a;
  Disk b;
  auto ada = Register::Create(Shop(0), a);
  auto bo = Register::Create(Shop(1), b);
  const auto first = ada.BeginWrite("Steve");
  const auto saved = bo.Receive(0, To(first, 1));
  assert(ada.Receive(1, To(saved, 0)).completed);

  const auto query = bo.BeginRead();
  const auto report = ada.Receive(1, To(query, 0));
  const auto copy = bo.Receive(0, To(report, 1));
  const auto second = ada.BeginWrite("Shirley");
  const auto later = bo.Receive(0, To(second, 1));
  assert(ada.Receive(1, To(later, 0)).completed);
  assert(To(bo.Retry(), 0) == To(copy, 0));

  // Both disks have moved on. A can acknowledge Bo's earlier pair.
  const auto ack = ada.Receive(1, To(copy, 0));
  const auto done = bo.Receive(0, To(ack, 1));
  assert(std::get<ReadResult>(*done.completed).value == "Steve");
  assert(bo.GetStatus().local.counter == 2);
}

void DelayedCopy() {
  Disk a;
  Disk b;
  auto bo = Register::Create(Shop(1), b);
  Step first;
  {
    auto ada = Register::Create(Shop(0), a);
    first = ada.BeginWrite("Steve");
  }

  auto ada = Register::Reopen(Shop(0), a);
  const auto second = ada.BeginWrite("Shirley");
  assert(first.started->sequence + 1 == second.started->sequence);
  const auto ack = bo.Receive(0, To(second, 1));
  const auto old_ack = bo.Receive(0, To(first, 1));
  assert(old_ack.outgoing.size() == 1 && bo.GetStatus().local.counter == 2 && b.image->generation == 2);
  Silent(ada.Receive(1, To(old_ack, 0)));
  const auto done = ada.Receive(1, To(ack, 0));
  const auto receipt = std::get<WriteReceipt>(*done.completed);
  assert(receipt.tag.counter == 2 && receipt.request == *second.started);
}

void OneDoor() {
  Disk disk;
  const Options shop{"door", 0, 1, 0, "Moon"};
  Reject<std::runtime_error>([&] { Register::Reopen(shop, disk); });
  {
    auto peer = Register::Create(shop, disk);
    Reject<std::logic_error>([&] { Register::Reopen(shop, disk); });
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

  Reject<std::logic_error>([&] { Register::Create(shop, disk); });
  auto peer = Register::Reopen(shop, disk);
  const auto read = peer.BeginRead();
  assert(read.started->sequence == 3 && std::get<ReadResult>(*read.completed).value.empty());
  const std::string binary(kMaxValue, '\0');
  assert(peer.BeginWrite(binary).completed);
  assert(std::get<ReadResult>(*peer.BeginRead().completed).value == binary);
}

void FailedSave(bool published) {
  Disk disk;
  {
    auto peer = Register::Create(Shop(0), disk);
    (published ? disk.after : disk.before) = [] { throw std::runtime_error("power cut"); };
    Reject<std::runtime_error>([&] { (void)peer.BeginWrite("Steve"); });
    Reject<std::logic_error>([&] { (void)peer.Retry(); });
    Reject<std::logic_error>([&] { (void)peer.GetStatus(); });
  }

  disk.before = {};
  disk.after = {};
  auto peer = Register::Reopen(Shop(0), disk);
  assert(!peer.GetStatus().pending);
  const auto next = peer.BeginWrite("Shirley");
  const uint64_t expected = published ? 2 : 1;
  assert(next.started->sequence == expected && peer.GetStatus().local.counter == expected);
}

void CheckIdentity() {
  Disk disk;
  auto options = Shop(0);
  {
    auto peer = Register::Create(options, disk);
    (void)peer.BeginWrite("Steve");
  }
  for (const auto& foreign : {Shop(1), Options{"other", 0, 3, 0, "Moon"}, Options{"sign", 0, 3, 1, "Moon"},
                              Options{"sign", 0, 3, 0, "Star"}, Options{"sign", 0, 3, 0, "Moon", "utf8"}}) {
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
  const Options multi{"sign", 1, 3, std::nullopt, "Moon"};

  // Only nullopt selects the multi-writer policy. Reject a peer number
  // that would turn into that policy at the C boundary.
  Reject<std::invalid_argument>([&] { Register::Create({"sign", 1, 3, UINT64_MAX, "Moon"}, b); });
  assert(!b.image);

  {
    auto single = Register::Create(Shop(0), a);
    auto writer = Register::Create(multi, b);
    Silent(writer.Receive(0, To(single.BeginWrite("Steve"), 1)));
    const auto query = writer.BeginWrite("Shirley");
    Silent(single.Receive(1, To(query, 0)));
    assert(writer.GetStatus().phase == Phase::kQuery);
    assert(To(query, 0) == To(writer.Retry(), 0));
  }

  Reject<std::runtime_error>([&] { Register::Reopen(Shop(1), b); });
  Reject<std::runtime_error>([&] { Register::Reopen({"sign", 0, 3, std::nullopt, "Moon"}, a); });

  auto alone = Register::Create({"door", 0, 1, std::nullopt, "Moon"}, c);
  const auto step = alone.BeginWrite("");
  assert(std::get<WriteReceipt>(step.completed.value()).tag == (Tag{1, 0}));
  assert(step.outgoing.empty() && c.image->generation == 2);
  assert(std::get<ReadResult>(alone.BeginRead().completed.value()).value.empty());
}

void LostReservation() {
  Disk a;
  Disk b;
  const Options options{"sign", 0, 3, std::nullopt, "Moon"};
  auto bo = Register::Create({"sign", 1, 3, std::nullopt, "Moon"}, b);
  Image old;
  {
    auto ada = Register::Create(options, a);
    old = *a.image;
    const auto query = ada.BeginWrite("Steve");
    const auto report = bo.Receive(0, To(query, 1));
    const auto copy = ada.Receive(1, To(report, 0));
    (void)bo.Receive(0, To(copy, 1));
  }

  // The host restored an intact old image. Bo has proof that a later
  // reservation existed. Stop before sending another name under it.
  a.image = old;
  auto ada = Register::Reopen(options, a);
  const auto query = ada.BeginWrite("Shirley");
  const auto report = bo.Receive(0, To(query, 1));
  Reject<std::runtime_error>([&] { (void)ada.Receive(1, To(report, 0)); });
  Reject<std::logic_error>([&] { (void)ada.Retry(); });
}

void Packets() {
  Disk a;
  Disk b;
  auto ada = Register::Create(Shop(0), a);
  auto bo = Register::Create(Shop(1), b);
  const auto packet = To(ada.BeginWrite("Steve"), 1);
  Silent(bo.Receive(2, packet));
  Silent(bo.Receive(1, packet));
  Silent(bo.Receive(3, packet));
  Silent(bo.Receive(0, packet + 'x'));
  for (size_t i = 0; i < packet.size(); ++i) {
    Silent(bo.Receive(0, packet.substr(0, i)));
  }
  assert(b.image->generation == 1);

  assert(bo.Receive(0, packet).outgoing.size() == 1);
  auto conflict = packet;
  conflict.back() = 'x';
  Reject<std::runtime_error>([&] { (void)bo.Receive(0, conflict); });
  Reject<std::logic_error>([&] { (void)bo.BeginRead(); });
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
