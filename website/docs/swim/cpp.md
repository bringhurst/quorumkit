---
sidebar_label: C++
description: Run three SWIM detectors in C++. Ask B to check the printer and deliver C's first reply during the second probe.
---

# C++: Can the printer answer twice?

Use [`swim::Detector`][header] to check on a peer from your C++ event
loop. Each step owns the packets it sends. You can put a reply in a
queue and deliver it after the sender has handled more events.

## Hold the first reply

The front desk A pings the upstairs printer C. Hold its reply at 1 ms.
At 3 ms A asks B for help. B gets an answer back to A at 7 ms.

A pings C again at 10 ms. Drop the ping and deliver the saved reply.
Which probe did C answer? When will A stop waiting?

Start with the tools in the [C++ guide](../tutorials/first-replica.md#getting-started).
Build the optional detector from the checkout root:

```sh
cmake -S . -B build/swim -DQUORUMKIT_BUILD_SWIM=ON
cmake --build build/swim
cmake --install build/swim --prefix "$PWD/build/swim-sdk"
cmake -S api/cpp/examples/swim -B build/relay -DCMAKE_PREFIX_PATH="$PWD/build/swim-sdk"
cmake --build build/relay
build/relay/printer_cpp
```

[printer.cpp][example] runs three detectors in one process. A, B and C
have IDs 1, 2 and 3. The program sets the clock and passes each packet
to the next desk.

```cpp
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
```

```text
Probe 1 answered through 2
Did the late reply finish probe 2? no
Probe 2 missed at 20 ms
```

Both replies name probe 1. At 11 ms A checks the [probe number][probe]
and keeps the timer for probe 2. At 13 ms the direct wait ends. A chose
no helpers this time, so it waits until the deadline at 20 ms. Then A
suspects C and starts a 20 ms grace period.
Try [giving C a chance to answer the suspicion](./c.md).

## Drive a detector

Link `QuorumKit::Swim`. Create, use and destroy each detector on one
thread. Scope exit closes it. Use a fresh node ID and boot number after
a restart. Open with up to 512 distinct peers from trusted discovery.
Keep the list fixed. Call `LastStep()` to read the starting rows and timers.

- Use one monotone clock per detector. Set `period` to at least three
  times `wait`. Call `Probe` once per period. Pick a subject and up to
  16 helpers from distinct live or suspected peers. Skip missed periods.
- Queue or drop each outgoing packet once. Give SWIM its own queue and
  limit its size and sends per second. Check endpoints and credentials
  against inventory. Protect the [whole datagram](./wire.md). Pass the
  authenticated sender on this hop to `Receive`.
- Replace the timer set after each successful call. Give `Timeout` the
  original token and the time the host ran it. A saved token can arrive
  after its probe finished.
- Read every `View` in `changes`. It names the observer, the local time
  and the report about a peer. `Notice` takes trusted updates about
  peers on the starting list. A [late reply](./detector.md) can carry
  a new report even when `result` is empty.

A finished probe sets `result`. Its incarnation comes from the start
of that probe. `via` names the helper on a relayed reply. A miss gives
the observer no right to remove a voter. For [orderly shutdown](./reports.md#what-if-c-leaves),
announce `Health::kLeft` at the last local `step.incarnation` through
trusted discovery and stop the detector.

Invalid input throws `std::invalid_argument` and leaves the previous
step intact. Discard a bad packet. Stop on `std::overflow_error` for
clock or counter exhaustion or `std::runtime_error` for a library failure.
If a copy runs out of memory after a step, `LastStep()` can copy it
again. Stop if you cannot tell which step succeeded. Send each packet
once.

[The Lean proof][proof] checks the fields of each successful step.
[The C++ test][test] closes B before A reads B's reply. Try that with
the program above by putting B and its two calls in a smaller scope.

[header]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/swim.hpp
[example]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/swim/printer.cpp
[probe]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Probe.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History/Native.lean
[test]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/swim/detector.cpp
