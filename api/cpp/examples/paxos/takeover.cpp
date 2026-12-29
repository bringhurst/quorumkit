#include <iostream>
#include <stdexcept>
#include <string>

#include "quorumkit/paxos/driver.hpp"

namespace {

using quorumkit::paxos::Driver;
using quorumkit::paxos::MemoryJournal;
using quorumkit::paxos::Peer;
using quorumkit::paxos::Step;

// Can the ferry office recover Alice's correction without a receipt?
// Keep each desk's disk outside its driver's lifetime. Choose one
// destination at a time so we can lose just the front desk's reply.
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
  MemoryJournal disk_a, disk_b, disk_c;

  auto b = Driver::Create({"file", 1, quorum}, disk_b);
  auto c = Driver::Create({"file", 2, quorum}, disk_c);

  {
    auto a = Driver::Create({"file", 0, quorum}, disk_a);
    const auto promise = b.Receive(0, To(a.Prepare(), 1));
    (void)a.Receive(1, To(promise, 0));

    // B's save gives Steve two votes. Drop its reply. The brace closes A.
    const auto correction = a.Submit("Steve");
    (void)b.Receive(0, To(correction, 1));
    std::cout << "Receipts at A: " << correction.ready.size() << '\n';
  }

  // C has no votes. B's promise brings Steve into C's ballot.
  const auto promise = b.Receive(2, To(c.Prepare(), 1));
  const auto recovery = c.Receive(1, To(promise, 2));
  const auto accepted = b.Receive(2, To(recovery, 1));
  const auto result = c.Receive(1, To(accepted, 2));
  const auto& entry = result.ready.at(0);
  const auto name = entry.command.value();
  std::cout << "Slot " << entry.slot << ": " << name << '\n';

  // Bob asks for the current name. Wait for this call's marker. No other
  // correction slips in between the recovered entry and the marker.
  const auto read = c.BeginReadBarrier();
  const auto ticket = read.started_read.value();
  const auto vote = b.Receive(2, To(read, 1));
  const auto answer = c.Receive(1, To(vote, 2));
  if (answer.ready.at(0).barrier == ticket) {
    std::cout << "Bob reads: " << name << '\n';
  }
}
