---
sidebar_label: Java
description: Give a printer room to answer a suspicion. Run two SWIM detectors and see what reaches the observer on the same ACK.
---

# Java: Why does A still suspect the printer?

The front desk A misses a reply from the upstairs printer C. On the next
probe C answers right away. Is that enough to stop A's suspicion timer?

Run two detectors in one JVM. The program sets the clock in milliseconds.
It drops the first ping and delivers the second. Try it once with two
report slots per packet and once with none.

Follow the [Java setup](./correction.md#getting-started) for JDK 25.
In `api/java/`, save this as `Probe.java`.

```java
import java.util.List;
import org.quorumkit.swim.Report;
import org.quorumkit.swim.Report.Health;
import org.quorumkit.swim.Swim;

void check(int room) {
  var swim = new Swim(3, 10, 20, 3, room);
  var desk = new Report(1, 0, Health.ALIVE);
  var printer = new Report(3, 0, Health.ALIVE);

  try (var a = swim.open(1, 7, 0, List.of(printer));
      var c = swim.open(3, 8, 0, List.of(desk))) {
    // Drop the first ping. Save the alarm so we can try it after the next reply.
    var lost = a.probe(0, 3);
    var waiting = a.timeout(3, lost.timers().getFirst());
    var miss = a.timeout(10, waiting.timers().getFirst());
    var alarm = miss.timers().getFirst();

    // The suspicion can travel on this ping only if the packet has room.
    var ping = a.probe(10, 3);
    var reply = c.receive(11, 1, ping.outgoing().getFirst().bytes());
    var back = a.receive(12, 3, reply.outgoing().getFirst().bytes());
    var result = back.result().orElseThrow();

    System.out.println("Report slots: " + room);
    System.out.println("Answer: " + result.outcome());
    System.out.println("C's incarnation: " + reply.incarnation());
    System.out.println("Timers at A: " + back.timers().size());

    var late = a.timeout(30, alarm);
    for (var view : late.changes()) {
      System.out.println("At 30 ms A marks C " + view.report().state());
    }
  }
}

void main() {
  check(2);
  check(0);
}
```

Build the optional detector and run the program:

```sh
./gradlew build -Pswim=true
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Probe.java
```

```text
Report slots: 2
Answer: DIRECT
C's incarnation: 1
Timers at A: 0
Report slots: 0
Answer: DIRECT
C's incarnation: 0
Timers at A: 1
At 30 ms A marks C DEAD
```

## What did C hear?

A waits 3 ms for a direct answer. It has no helpers, so it waits out
the rest of the 10 ms probe period. At 10 ms A suspects C. The grace
period gives C another 20 ms to [answer the suspicion](../swim/reports.md).

With room for two reports, A sends its own arrival and the suspicion
on the second ping. C raises its incarnation to 1 and includes that
news on the ACK. A finishes the probe and cancels the alarm. Try the
old alarm at 30 ms. A has no change to report.

With zero slots, C hears only the ping. The ACK finishes the probe.
A still has a suspicion at incarnation 0. At 30 ms A marks C dead.
Bob can watch page seven come out at that very moment. A's view gives
it no right to [remove a voter](./membership.md) or release a lock.

## Did the snapshot cause the warning?

Put the printer and a [fee book](./snapshot-age.md) on one virtual
clock. In [the pause experiment][pause], A and B both ping C at 0 ms.
Pause A's detector for 15 ms. Each trip takes one millisecond each way.
B hears back at 2 ms. C's answer to A stays in the queue.

The queue peaks at two packets. The two pings and two replies carry
288 bytes in all. At 4 ms the fee book saves its snapshot with one
reply still waiting in the detector queue. A wakes at 15 ms, twelve
milliseconds after its first timer was due. It reports a miss and
suspects a working printer. A fresh probe clears the warning at 17 ms.

Repeat the same pause with automatic capture off. The queue, timer and
false alarm match. The pause was an input to the experiment. Simulated
saves take no virtual time. Measure an actual disk and owner thread
before using these numbers to set a timeout.

[pause]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/registry/ProbeTest.java

## Run the detector on your event loop

Open, use and close each [detector][detector] on one platform thread.
Start with up to 512 distinct remote node IDs from trusted discovery.
Read `lastStep()` for the initial rows and timers. The list of IDs stays
fixed. On orderly departure, publish `LEFT` through discovery at the
last local `incarnation()` and close. Use a fresh ID and boot number
after a restart. Keep departed rows while old reports can arrive.

- Use one monotone clock per observer. Pass the time you processed
  each event. Use `Long.compareUnsigned` for clock readings, IDs and
  counters. Give `Swim` nonnegative durations and send limits.
- Start one probe per period. Pick an `ALIVE` or `SUSPECT` subject and
  up to 16 distinct helpers from the other eligible peers. To ask B
  with ID 2 for help, include B at open and call `a.probe(now, 3, 2)`.
- Replace all timers after each event. Pass the whole timer back to
  `timeout`. Use `changes()` to update the local view. Each row names
  the observer, report and local observation time. A probe result gives
  the incarnation at probe start. The same step can bring a newer one.
- Check each route and authenticate each hop. Pass the verified sender
  and the entire [SWIM1 packet](../swim/wire.md) to `receive`. Protect
  all the bytes. Allow up to 1,143 bytes per packet and agree on 0 to
  64 report slots. Give probes a separate queue, a size limit and a
  send rate limit. Each report gets at most three sends in this example.
  Lost packets count. Use `notice` for trusted updates about known peers.

[Steps][step] own their packets, timers and observations. An invalid
input throws `IllegalArgumentException` and leaves the last step intact.
`lastStep()` copies that step again. Send each packet once. Stop if you
lose track of which event succeeded. Stop on `ArithmeticException`
for clock or counter exhaustion.

The Java code calls the [C API][api] through the JDK's foreign function
and memory API. The [Lean proof][proof] relates each successful native
step to the [detector rules][rules]. The host owns the clock, sampling,
authentication and delivery. [See what a pause does](../swim/delays.md)
when four observers share a network.

[detector]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/swim/Detector.java
[step]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/swim/Step.java
[api]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/swim.h
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History/Native.lean
[rules]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Detector.lean
