#include <iostream>
#include <optional>
#include <stdexcept>
#include <utility>

#include "quorumkit/abd/register.hpp"

namespace {
namespace abd = quorumkit::abd;

// How can Charlie see Steve at C if every packet from Ada gets lost?
// Give each door a disk that outlives the peer. Start with Steve at A
// alone. Predict what Bo leaves on disk at B after reading through A.
class Disk final : public abd::Store {
 public:
  std::optional<abd::Image> Load() override { return image_; }
  void Save(abd::Image image) override { image_ = std::move(image); }

 private:
  std::optional<abd::Image> image_;
};

// Our network delivers just one packet from each step. In a live shop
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
  const abd::Options first{"sign", 0, 3, 0, "Moon"};
  {
    auto ada = abd::Register::Create(first, a);
    const auto write = ada.BeginWrite("Steve");
    std::cout << "Receipts for Ada: " << write.completed.has_value() << '\n';
  }

  auto bo = abd::Register::Create({"sign", 1, 3, 0, "Moon"}, b);
  {
    auto neighbor = abd::Register::Reopen(first, a);
    std::cout << "Bo: " << Read(1, bo, 0, neighbor).value << '\n';
  }

  auto charlie = abd::Register::Create({"sign", 2, 3, 0, "Moon"}, c);
  std::cout << "Charlie: " << Read(2, charlie, 1, bo).value << '\n';
}
