---
sidebar_label: Power cuts
description: Try every power cut while a voter saves Ada's receipt and Steve's next order arrives.
---

# Which copy survives the power cut?

A and B sell the telescope to Ada. A sends B the next order, *Steve*,
in slot 2. B has started writing a [checkpoint](./index.md#when-can-b-erase-a-vote)
through slot 1. Can B finish the write after it votes for Steve?

Try it in [the model][model]. Put Steve's vote between the file sync
and the rename. Predict what B will tell C after a restart.

```sh
cmake -S tests -B build/drawing
cmake --build build/drawing --target paxos_checkpoint
./build/drawing/paxos_checkpoint
```

```text
checkpoint states=220 transitions=520 depth=12 terminals=10 cutoffs=0 complete
```

Each **generation** holds the whole local record. It includes the
promise, the till with its cut and receipts, and the votes above the
cut. Here's how B publishes one generation:

1. Write the replacement and sync its contents.
2. Check the promise and suffix again. If either changed, throw away
   the replacement and write another one.
3. Rename the replacement. Finish syncing the directory before serving
   another request. A crash during this step can leave either version.
4. Retire the old generation. B can now recover from the new one.

## Try the wrong copy

The fourth run skips the second check for suffix votes. Read its five
steps in order:

```text
write B's checkpoint through slot 1
sync replacement
B saves Steve in slot 2
rename replacement
restart B with replacement
```

A and B have chosen Steve. C can ask B about slot 2 and hear that
nobody voted. The observer catches the missing vote at the restart.
It remembers every save at B, including the ones that a later disk
write could hide.

Try losing a promise the same way. Or retire the old generation before
the replacement has a name. Each change has its own failing run. In the
second run, C ignores the cut in B's reply and sells Ada's slot to Bo.
A can still vote in that slot. A and C make a majority.

## What's in one generation?

Open [the sample disk](https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/generation.cpp).
Look for `kGolden`. B saved Ada's receipt through slot 1. B kept its
vote for Steve in slot 2. Can you find B's promise for ballot 6?

```sh
cmake --build build/drawing --target paxos_generation
./build/drawing/paxos_generation
```

[The disk codec](https://github.com/bringhurst/quorumkit/blob/master/cpp/src/paxos/records.cpp)
packs one generation into one file. The first part names `PaxosDisk2`,
the group, the three quorum numbers, the peer and the application
format. Then come the generation number, promise, cut and application
bytes. Count the votes after the cut. Each vote gives a slot, ballot
and tagged entry. Integers use network byte order.

The last 12 bytes hold the body length and the Adler-32 checksum of
the body and length. The reader checks both before allocating the till
or vote table. Try shortening the file by a byte or changing a letter
in Ada's name. A damaged generation stops recovery. An older file can
have a valid checksum and lack B's latest promise. The host must prevent
rollback and keep the authoritative name on stable storage.

The format name takes 1 to 255 bytes. The state takes up to 8 MiB. At
cut zero the state is empty. A later cut can also have an empty state.
The slot number tells those cases apart. This test exercises the private
codec. Full-log groups keep their own `PaxosDisk1` format.

## Can B replace the till halfway through a copy?

C asks for the checkpoint B offered through slot 12. B sends one page,
saves a new till through slot 14 and loses the next reply. Try repeating
C's request. Which generation should it name?

```sh
cmake --build build/drawing --target paxos_transfer
./build/drawing/paxos_transfer
```

Open [the transfer test](https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/paxos/transfer.cpp).
B pins the bytes at the promise. The request names B, the takeover ballot,
B's generation, the cut, the total length, the checksum and the next byte
offset. Both directions check the group, quorum sizes, application format
and authenticated sender. The transfer packets use `PaxosCopy1`.

[The receiver](https://github.com/bringhurst/quorumkit/blob/master/cpp/src/paxos/transfer.cpp)
asks for one page of up to 64 KiB at a time. It ignores duplicates, gaps
and replies from an earlier ballot. A missing page leaves the request
unchanged. An empty till takes one empty reply. A failed final checksum
starts the copy again at byte zero.

One pin and one incoming copy cost up to 8 MiB each, plus one page and
packet buffers. B can keep using its newer state while C copies the old
one. Losing the pin on restart can force a fresh prepare. This test drives
the transfer code directly and chooses when to replace the source.

## What did we try?

The model has three voters, two slots, one cut and two ballots. A has
voted in both slots at ballot 1. B has applied the first. C has promised
itself ballot 3. The queue starts with A's second accept and C's prepare
for B. Deliver either first. Try B's promise reply, a copy of the till
if needed, C's local save and A's vote with C in that order. Each of
those steps can race with B's publication. B can restart once before or
after any step. A restart ends B's checkpoint attempt. Messages survive.

Every step costs one. The breadth-first search visits each complete
state once. It tries no packet loss, duplicates, timers or election
retries. Only the two arrivals at B can force a rewrite. Ordinary saves
are atomic. This model tests the publication order. Exercising a real
file system also requires failures in writes, renames and syncs.

## Will E print the same receipt?

Try a real takeover. E misses every sale. B saves the till through
slot 2, including a read marker. C saves it through slot 1. A loses
all its sends for Charlie's order in slot 3. Restart everyone and
prepare at E. Which cashier could tell E about Charlie?

```sh
cmake --build build/drawing --target paxos_till
./build/drawing/paxos_till
```

```text
3/3 cut=2 replay=5 receipts=2
4/2 cut=2 replay=5 receipts=2
5/1 cut=2 replay=5 receipts=3
```

[Follow the two tills][till]. The C++ driver keeps every vote and
replays all seven slots. A second till starts from the greatest cut
in E's first prepare quorum. It uses an independent reader for the
saved votes and promises. Compare each of the five later slots with
E's disk and deliveries, then compare the receipt tables.

Only A saved Charlie's order. With three or four promises, E can take
over without asking A. Slot 3 becomes a no-op. With five promises,
A's one vote chose the order. E has to ask A and learns about Charlie.

In every run, Ada retries her first order in slot 4 and gets her
original receipt. She tries the same number with a different name in
slot 5. The till refuses. Bo gets his receipt in slot 6. Slot 7 holds
a second read marker. Where does E put the next order?

The test keeps the checkpoints in memory beside the real disk images.
It checks replay before any vote is deleted. Each promise carries
the full vote table.

[model]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/checkpoint.cpp
[till]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/till.cpp
