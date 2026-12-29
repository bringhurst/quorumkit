---
sidebar_label: C
description: Run two SWIM detectors in C. Delay a timer, send a suspicion to the printer and check which timers the reply cancels.
---

# C: Who was late, A or the printer?

SWIM helps a host investigate missed replies. Use the [C API][header]
when your event loop already handles timers and datagrams. Give the
[detector](./detector.md) the time you process each event. Check how
late the observer ran its timer before sending someone upstairs.

## Give C a chance to answer

The front desk A pings printer C at 0 ms. Drop the ping. A sleeps until
36 ms. Its deadline was 10 ms. Does the 20 ms grace period run out
while A sleeps? What happens if the next ping gets through?

Start with the tools in the [C guide](../api/c.md#getting-started).
Build the optional detector from the checkout root:

```sh
cmake -S . -B build/swim -DQUORUMKIT_BUILD_SWIM=ON
cmake --build build/swim
cmake --install build/swim --prefix "$PWD/build/swim-sdk"
cmake -S api/c/examples/swim -B build/printer -DCMAKE_PREFIX_PATH="$PWD/build/swim-sdk"
cmake --build build/printer
build/printer/printer_c
```

[printer.c][example] runs two detectors in one process. The program
chooses the times and passes each packet straight to its destination.

```c
// The front desk sleeps past the probe deadline. When does the printer get its 20 ms to answer?
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "quorumkit/swim.h"

static void check(quorumkit_swim_status status) {
  if (status != QUORUMKIT_SWIM_OK) {
    fprintf(stderr, "SWIM error %d\n", status);
    exit(1);
  }
}

static quorumkit_swim* start(uint64_t node, uint64_t neighbor) {
  const quorumkit_swim_options options = {
      .node = node, .boot = 1, .wait = 3, .period = 10, .grace = 20, .copies = 3, .room = 2};
  const quorumkit_swim_report row = {neighbor, 0, QUORUMKIT_SWIM_ALIVE};

  quorumkit_swim* desk;
  quorumkit_swim_step step;
  check(quorumkit_swim_open(&options, 0, &row, 1, &desk, &step));
  return desk;
}

int main(void) {
  quorumkit_swim* a = start(1, 3);
  quorumkit_swim* c = start(3, 1);
  quorumkit_swim_step step;

  // Drop the first ping. A sleeps through its deadline.
  check(quorumkit_swim_probe(a, 0, 3, NULL, 0, &step));
  check(quorumkit_swim_timeout(a, 36, step.timers, &step));
  printf("A woke %" PRIu64 " ms late\n", step.result->observed_at - step.result->deadline);
  printf("A will check its suspicion at %" PRIu64 " ms\n", step.timers[0].due);

  // The next ping tells C about the suspicion. What comes back?
  check(quorumkit_swim_probe(a, 40, 3, NULL, 0, &step));
  const quorumkit_swim_packet ping = step.packets[0];
  check(quorumkit_swim_receive(c, 41, 1, ping.data, ping.size, &step));

  // C owns the reply bytes. Pass them to A before the next call on C.
  const quorumkit_swim_packet ack = step.packets[0];
  check(quorumkit_swim_receive(a, 42, 3, ack.data, ack.size, &step));

  if (step.change_count) {
    printf("A sees C at incarnation %" PRIu64 "\n", step.changes[0].report.incarnation);
  }
  printf("Timers left at A: %zu\n", step.timer_count);

  check(quorumkit_swim_close(c));
  check(quorumkit_swim_close(a));
  return 0;
}
```

```text
A woke 26 ms late
A will check its suspicion at 56 ms
A sees C at incarnation 1
Timers left at A: 0
```

A first suspects C at 36 ms. That's when its grace period starts.
At 40 ms A has two timers. One belongs to the new probe. The other
belongs to the suspicion about C at incarnation 0.

C reads that suspicion and sends back an ACK carrying its refutation.
The ACK finishes the probe. The report of incarnation 1 cancels the
suspicion. Try setting `room` to zero. The ACK arrives alone.
A keeps its suspicion timer.

## Put the detector in an event loop

Link `QuorumKit::SwimC`. Open, drive and close each handle on one thread.
Use a fresh node ID and boot number after a restart. Start with up to
512 distinct peers from trusted discovery. The list stays fixed. Use
`quorumkit_swim_notice` for trusted updates about these peers.

- Use one monotone clock per observer. Leave at least three times `wait`
  in each `period`. Once per period, pick a peer and up to 16 helpers.
  Choose distinct live or suspected nodes. Call `quorumkit_swim_probe`.
  Skip any periods you slept through.
- Copy each packet into a separate SWIM queue or drop it. Limit the
  queue size and sends per second. Reserve time for other traffic.
  Check credentials and endpoints against inventory. Protect the
  [whole packet](./wire.md) and pass the authenticated sender to
  `quorumkit_swim_receive`.
- Replace the timer set after each successful call. Pass a saved timer
  and the current time to `quorumkit_swim_timeout`. An old timer can
  already be in the queue when a reply cancels it.
- Read `result` when present. Its incarnation comes from the start of
  the probe. Read all `change_count` rows even on a step with no result.
  Open returns all starting rows. Later calls return each changed row
  with its observer, subject, incarnation, state and local time.

Copy any data you need past the next successful call on that handle or
its close. A failed call leaves the previous step intact. Never send
its packets twice. Discard invalid packets. Stop on counter or clock
exhaustion. `QUORUMKIT_SWIM_UNAVAILABLE` means the library could not
start the detector or return all its effects.

For [orderly shutdown](./reports.md#what-if-c-leaves),
announce `LEFT` at the last local `step.incarnation` and close.

[The Lean proof][proof] ties each successful step to one detector event
and checks the order and contents of the returned fields. [The C test][test]
passes back an old alarm after C answers. A still sees C alive.
Only the voting protocol can change its group.

[header]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/swim.h
[example]: https://github.com/bringhurst/quorumkit/blob/master/api/c/examples/swim/printer.c
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History/Native.lean
[test]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/swim/detector.c
