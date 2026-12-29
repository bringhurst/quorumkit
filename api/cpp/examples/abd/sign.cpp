#include <iostream>
#include <optional>
#include <stdexcept>
#include <utility>

#include "quorumkit/abd/register.hpp"

namespace {
namespace abd = quorumkit::abd;

// How does Steve get from the front door to the side entrance?
// The Registry gives each door a disk. Only the front desk has the
// new name when the lights go out. Watch what Bob leaves behind.
class Disk final : public abd::Store {
 public:
  std::optional<abd::Image> Load() override { return image_; }
  void Save(abd::Image image) override { image_ = std::move(image); }

 private:
  std::optional<abd::Image> image_;
};

// Our network delivers just one packet from each step. In a live group
// the transport checks the sender before calling Receive.
abd::Step Deliver(abd::Peer sender, const abd::Step& step, abd::Peer to, abd::Register& door) {
  for (const auto& packet : step.outgoing) {
    if (packet.to == to) {
      return door.Receive(sender, packet.bytes);
    }
  }
  throw std::logic_error("No packet for this door");
}

// A local door and one neighbor form a majority. See ABD, section 4.
abd::ReadResult Read(abd::Peer here, abd::Register& reader, abd::Peer there, abd::Register& neighbor) {
  const auto query = reader.BeginRead();
  const auto report = Deliver(here, query, there, neighbor);
  const auto copy = Deliver(there, report, here, reader);

  // The local door has saved its copy. Wait for a second disk before returning the name.
  const auto saved = Deliver(here, copy, there, neighbor);
  const auto done = Deliver(there, saved, here, reader);
  const auto& answer = std::get<abd::ReadResult>(done.completed.value());
  if (answer.request != query.started.value()) {
    throw std::logic_error("Wrong read");
  }
  return answer;
}

}  // namespace

int main() {
  Disk a, b, c;
  const abd::Options first{"sign", 0, 3, 0, "Gale"};

  // The lights go out at the front desk with both notices still in
  // Alice's outbox. The outbox goes away with the handle. The disk stays.
  {
    auto alice = abd::Register::Create(first, a);
    const auto write = alice.BeginWrite("Steve");
    std::cout << "Receipts for Alice: " << write.completed.has_value() << '\n';
  }

  // Bob gets the front desk open long enough to read its board.
  auto bob = abd::Register::Create({"sign", 1, 3, 0, "Gale"}, b);
  {
    auto neighbor = abd::Register::Reopen(first, a);
    std::cout << "Bob: " << Read(1, bob, 0, neighbor).value << '\n';
  }

  // The front desk is dark again. Carol can ask only Bob's desk for help.
  auto carol = abd::Register::Create({"sign", 2, 3, 0, "Gale"}, c);
  std::cout << "Carol: " << Read(2, carol, 1, bob).value << '\n';
}
