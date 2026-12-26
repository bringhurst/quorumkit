---
sidebar_label: 'C++: Restart a door'
---

# Lose every packet from Ada

Ada loses power after saving Steve at one door. Can Bo and Charlie
still find it? Run [the C++ sign][sign] with the
[installed SDK](../how-to/package.md). Set `CMAKE_PREFIX_PATH` to the
install directory.

```sh
cmake -S api/cpp/examples/abd -B build/doors
cmake --build build/doors
./build/doors/sign
```

```text
Receipts for Ada: 0
Bo: Steve
Charlie: Steve
```

The example keeps three disks in memory. Shut down A after its local
save. Drop all of Ada's packets. Reopen A for Bo's read through B and A.
Now shut down A again. Charlie can reach only C and B. Look at the two
`Deliver` calls after `copy` in `Read`. Which door has to remember Steve
when Bo goes home?

[Run the same power cut in Python](./python.md). Change the order of
restarts and give Ada another chance to collect her receipt.

## Take a door offline in C++

What if Bo loses power after painting B? Open [the interrupted read][reader].
The line `deliver copy 1 fromA` takes A's answer from step `fromA` and
delivers it to peer 1. Bo's [register] saves Steve in B's local image.
We keep the packets that Bo would have sent in step `copy`. Try stopping
Bo before that line. Where can Charlie find Steve now?

```sh
cmake -S tests -B build/sign
cmake --build build/sign --target abd_schedule
./build/sign/abd_schedule --replay tests/simulation/abd/interrupted-reader.case
./build/sign/abd_schedule --replay tests/simulation/abd/power-cuts.case
./build/sign/abd_schedule --fanout
```

Each [schedule] drives the C++ peer and checks the resulting calls and
replies with the [customer's checker][checker]. Repeat a `deliver` line
with a new step name to deliver a duplicate. Omit a delivery to lose the
packet. The [minority][minority] tries both. `--fanout` checks the last
reply needed at 2, 3, 4, 5 and 64 peers.

Link `QuorumKit::Abd`. Use `Register::Create` with an empty store. Each
peer needs its own store. Use one thread from open to close. `BeginWrite`
accepts up to 65,536 bytes from an eligible writer. `BeginRead` works
at any peer. Keep serving incoming packets with `Receive` while a local
call waits. Only `Step.completed` carries a result. It can arrive in the
first step at a one-peer shop.

A retry resends the outstanding request to peers that haven't answered.
Save the entire new image and generation atomically before returning
from `Store::Save`. On error, throw and discard the handle. Use
`Register::Reopen` with the latest durable image. The host must stop a
peer that has lost its disk or fallen back to an older generation.

In [the power cuts][cuts], compare a failure just before a save with
one just after. The second spends a request number even if the client
never sees a receipt. A write with a lost reply can still take effect.
Starting another write gives the shop a new order.

## Give every door a paintbrush

What happens if both cashiers see zero? Set the writer field to
`std::nullopt` at every peer when creating a new group.

```cpp
quorumkit::abd::Options options{"shared-sign", 1, 3, std::nullopt, "Moon"};
auto bo = quorumkit::abd::Register::Create(options, disk);
auto query = bo.BeginWrite("Shirley");
```

Bo reserves a request number and asks a majority. He chooses a counter
above the largest answer and his own last reservation. He saves that
counter and his local copy together before sending any copies. Each
member owns a separate sequence of counters. Keep one live owner of
each identity. Use a fresh group name when changing the writer policy.

```sh
./build/sign/abd_schedule --race
./build/sign/abd_schedule --replay tests/simulation/abd/two-writers.case
./build/sign/abd_schedule --replay tests/simulation/abd/reserved-write.case
```

`--race` gives Ada and Bo the same two starting counters. Deliver their
four copies in any order, then deliver the four acknowledgments in any
order. In all 576 runs both writers get one receipt each. Restart both.
Charlie sees Shirley because `(1, 1)` comes after `(1, 0)`.

In [the lost reply][race], Bo gets one remote copy through and goes
offline. Charlie can finish the write. In [the power cut][reserve],
Bo stops just after saving the counter. Find the next number he uses.
Why does Charlie need number three on his very first write?

[Trace both writes](./history.md#what-if-bo-can-write-too) through the proof.

[sign]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/examples/abd/sign.cpp
[register]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/abd/register.hpp
[schedule]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/schedule.cpp
[race]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/two-writers.case
[reserve]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/reserved-write.case
[reader]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/interrupted-reader.case
[cuts]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/power-cuts.case
[minority]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/minority.case
[checker]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/abd/history.hpp
