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

[model]: https://github.com/bringhurst/quorumkit/blob/master/tests/simulation/paxos/checkpoint.cpp
