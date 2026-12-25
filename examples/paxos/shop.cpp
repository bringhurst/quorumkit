#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "quorumkit/paxos/driver.hpp"

namespace {

using quorumkit::paxos::Driver;
using quorumkit::paxos::Peer;
using quorumkit::paxos::Step;

// Can C find Ada's order if A dies before B's reply arrives? Pass just
// the packets we want to deliver. Each peer keeps its own simulated disk.
class Disk final : public quorumkit::paxos::Store {
 public:
  std::optional<std::string> Load() override { return image_; }
  void Save(std::string image) override { image_ = std::move(image); }

 private:
  std::optional<std::string> image_;
};

std::string To(const Step& step, Peer peer) {
  for (const auto& packet : step.outgoing) {
    if (packet.to == peer) {
      return packet.bytes;
    }
  }
  throw std::logic_error("Missing packet");
}

}  // namespace

int main() {
  const quorumkit_paxos_configuration quorum{3, 2, 2};
  Disk disk_a, disk_b, disk_c;
  auto b = Driver::Create({"moon", 1, quorum}, disk_b);
  auto c = Driver::Create({"moon", 2, quorum}, disk_c);

  {
    auto a = Driver::Create({"moon", 0, quorum}, disk_a);
    const auto promise = b.Receive(0, To(a.Prepare(), 1));
    (void)a.Receive(1, To(promise, 0));

    // B writes Steve to disk. Lose the reply and crash A.
    const auto order = a.Submit("Steve");
    (void)b.Receive(0, To(order, 1));
    std::cout << "Receipts at A: " << order.ready.size() << '\n';
  }

  // C has no votes. B's promise brings Steve into C's ballot.
  const auto promise = b.Receive(2, To(c.Prepare(), 1));
  const auto recovery = c.Receive(1, To(promise, 2));
  const auto accepted = b.Receive(2, To(recovery, 1));
  const auto result = c.Receive(1, To(accepted, 2));
  const auto& sale = result.ready.at(0);
  const auto sign = sale.command.value();
  std::cout << "Slot " << sale.slot << ": " << sign << '\n';

  // Bo asks for the name. The sign is local until we have applied the
  // marker for this call. In this run no other order intervenes.
  const auto read = c.BeginReadBarrier();
  const auto ticket = read.started_read.value();
  const auto vote = b.Receive(2, To(read, 1));
  const auto answer = c.Receive(1, To(vote, 2));
  if (answer.ready.at(0).barrier == ticket) {
    std::cout << "Bo reads: " << sign << '\n';
  }
}
