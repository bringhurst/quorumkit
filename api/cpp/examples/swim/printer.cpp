// The upstairs printer answers twice. How many probes can those replies finish?
#include <iostream>
#include <vector>

#include "quorumkit/swim.hpp"

namespace swim = quorumkit::swim;

swim::Detector Open(swim::Node node) {
  std::vector<swim::Report> others;
  for (swim::Node id : {1, 2, 3}) {
    if (id != node) {
      others.push_back({id, 0, swim::Health::kAlive});
    }
  }

  const swim::Options options{.node = node, .boot = 1, .wait = 3, .period = 10, .grace = 20, .copies = 3, .room = 2};
  return swim::Detector(options, others, 0);
}

int main() {
  auto a = Open(1);
  auto b = Open(2);
  auto c = Open(3);

  // Hold C's direct reply. Can B get an answer back to A first?
  const swim::Node helpers[] = {2};
  const auto ping = a.Probe(0, 3, helpers);
  const auto direct = c.Receive(1, 1, ping.outgoing.at(0).bytes);

  const auto ask = a.Timeout(3, ping.timers.at(0));
  const auto retry = b.Receive(4, 1, ask.outgoing.at(0).bytes);
  const auto ack = c.Receive(5, 2, retry.outgoing.at(0).bytes);
  const auto relay = b.Receive(6, 3, ack.outgoing.at(0).bytes);
  const auto first = a.Receive(7, 2, relay.outgoing.at(0).bytes).result.value();
  std::cout << "Probe " << first.sequence << " answered through " << first.via.value() << '\n';

  // Drop the second ping. The first step still owns the direct reply
  // after C has handled B's ping. Its sequence number still says one.
  const auto next = a.Probe(10, 3);
  const auto late = a.Receive(11, 3, direct.outgoing.at(0).bytes);
  std::cout << "Did the late reply finish probe " << next.timers.at(0).sequence() << "? "
            << (late.result ? "yes" : "no") << '\n';

  const auto waiting = a.Timeout(13, late.timers.at(0));
  const auto miss = a.Timeout(20, waiting.timers.at(0)).result.value();
  std::cout << "Probe " << miss.sequence << " missed at " << miss.observed_at << " ms\n";
}
