#include <iostream>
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
Driver::Save SaveTo(std::string& disk) {
  return [&](std::string image) { disk = std::move(image); };
}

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
  std::string disk_a, disk_b, disk_c;
  Driver b({"moon", 1, quorum}, SaveTo(disk_b));
  Driver c({"moon", 2, quorum}, SaveTo(disk_c));

  {
    Driver a({"moon", 0, quorum}, SaveTo(disk_a));
    const auto promise = b.Receive(0, To(a.Prepare(), 1));
    (void)a.Receive(1, To(promise, 0));

    // B writes Steve to disk. Lose the reply and crash A.
    const auto order = a.Submit("Steve");
    (void)b.Receive(0, To(order, 1));
    std::cout << "Receipts at A: " << order.ready.size() << '\n';
  }

  // C has an empty disk. B's promise brings Steve into C's ballot.
  const auto promise = b.Receive(2, To(c.Prepare(), 1));
  const auto recovery = c.Receive(1, To(promise, 2));
  const auto accepted = b.Receive(2, To(recovery, 1));
  const auto result = c.Receive(1, To(accepted, 2));
  const auto& sale = result.ready.at(0);
  std::cout << "Slot " << sale.slot << ": " << sale.command.value() << '\n';
}
