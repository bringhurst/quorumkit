---
sidebar_label: Check a packet
description: Send a SWIM ping and ACK between two Lean detectors. Cut the ACK inside its last report and check the timer and both rows.
---

# How much of an ACK can A use?

SWIM puts [reports](./reports.md) on probe packets. Use one datagram
for a reply and all its news. Check the whole datagram before stopping
a timer or changing any row.

## Lose one byte

The back desk B closes for the day. Printer C gets the departure
notice. The front desk A suspects C and pings it. The printer answers with two reports:

1. B left.
2. C is alive at incarnation 1.

The last byte goes missing. Will A stop waiting? What will it say
about B?

Run [two detectors in one Lean process][example] from the
[checkout root](../how-to/build-and-test.md):

```sh
lake build QuorumKit.SWIM
lake env lean --run lean/examples/swim/Wire.lean
```

```text
88 bytes: A keeps waiting and still sees B alive
89 bytes: A stops the timer, learns B left and sees C alive at 1
```

A refuses the short packet. The host keeps A's detector and timers.
Try the full reply at the same time, 2 ms into the probe. A can now
match the ACK and update both rows.

## Read the packet

`SWIM1` is QuorumKit's format for the messages in [SWIM §§3.1 and 4.1][paper].
The header takes 55 bytes. Count offsets from zero. Write each eight-byte
number as an unsigned integer, high byte first.

| Offset | Bytes | Field |
| --- | --- | --- |
| 0 | 5 | ASCII `SWIM1` |
| 5 | 8 | Sender on this hop |
| 13 | 1 | Ping 0, request 1, ACK 2, forwarded ACK 3 |
| 14 | 1 | Number of reports, 0 through 64 |
| 15 | 8 | Destination on this hop |
| 23 | 8 | Observer that started the probe |
| 31 | 8 | Observer's boot number |
| 39 | 8 | Probe sequence number |
| 47 | 8 | Probe subject |

Each report takes 17 bytes. Write the state in one byte, then the
subject and incarnation in eight bytes each. Use 0 for alive, 1 for
suspect, 2 for dead and 3 for left. Keep timers, observation times and
send counts local.

For example, a helper can forward C's ACK to A. The sender field names
the helper. The observer and subject still name A and C. A checks that
it asked this helper about [this probe](./index.md).

## What does the host check?

Use honest peers with [fresh identities](./reports.md#what-if-c-leaves)
and a monotone clock at each desk. Check credentials and routes against
trusted inventory. Authenticate the sender and protect the bytes on
every hop. A change to one byte can turn one valid ID into another.

- Pick at most 64 report slots. Allow 55 bytes plus 17 per slot on
  each link. The largest packet takes 1,143 bytes.
- Call [`Wire.encode`][wire] with the local node ID and each outgoing
  datagram. Stop on a number that no longer fits. Never wrap a counter.
- Pass the local time, authenticated sender and bytes to `Detector.receive`.
  `Wire.decode` checks the format and sender. [The detector](./detector.md)
  checks the destination, roster, slot limit and duplicate subjects.
  Process each accepted step like any other detector event.

[The proofs][proof] check both directions. `round_trip` recovers every
field in order. `complete` accounts for every byte on a successful read.
`sender_id` checks which sender can pass. `delivery` gives the same
result as handing the original datagram to the detector.

[Cut the ACK at every byte][tests] or [replay four detectors](./delays.md).
The replay checks the bytes of each packet, including the ones we drop.

[example]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/swim/Wire.lean
[paper]: https://www.cs.cornell.edu/projects/Quicksilver/public_pdfs/SWIM.pdf
[wire]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Wire.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History/Wire.lean
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/SWIMWire.lean
