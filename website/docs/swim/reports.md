---
sidebar_label: Suspicion and refutation
description: Run a SWIM suspicion timer in Lean. Let the printer answer, then lose the answer and see what A reports.
---

# Can C stop A's timer?

The front desk has had no answer from the upstairs printer in 10 ms.
Alice gives it another 20. At 30 ms the desk marks the printer dead.
At 31 ms a reply arrives.

Should Alice send someone upstairs?

Look inside the reply. The printer C numbers its announcements. SWIM
calls this number an *incarnation*. Only C can raise it. The front desk
A was waiting for news about 0. The reply says 1.

## Give C another 20 ms

Start again at the end of the [probe](./index.md). Neither the printer
nor the back desk B answered in time. A sets the alarm for 30 ms and
tells C about the miss. What happens to the alarm if the reply takes
just 4 ms?

Run [the example][example] from the [checkout root](../how-to/build-and-test.md):

```sh
lake build QuorumKit.SWIM
lake env lean --run lean/examples/swim/Reports.lean
```

```text
10 ms: A suspects C at incarnation 0
14 ms: A hears from C at incarnation 1
30 ms: Without that answer, A marks C dead
```

The last two lines show two runs from the same miss. In the first,
C receives the suspicion and calls `Owner.refute`. C announces that
it's alive at incarnation 1. A gets the news at 14 ms. Try firing the
old alarm at 30 ms. A ignores it.

In the second run, hold the reply until after the alarm. A marks C dead
at incarnation 0. Now deliver the reply at 31 ms. The last `guard` in
`printer` checks that Alice ends up with the same report in both runs:
alive at 1. Only the second run gave her a reason to take the stairs.

## Which report wins?

A keeps [one row][rules] for C. Compare reports about the same node.
The higher incarnation wins. Break ties in this order, strongest first:

| State | Who can start the report? | How should A's host respond? |
| --- | --- | --- |
| `left` | C on an orderly shutdown | Stop probing C and keep the row. |
| `dead` | An observer whose suspicion expired | Stop probing C and keep the row. |
| `suspect` | An observer that missed C | Keep probing C. Start a local timer on the first suspicion. |
| `alive` | C on joining or refuting a report | Make C a probe target. |

A duplicate keeps the original time. B can relay A's suspicion.
B starts its own timer when it first learns of the suspicion. Each
observer uses a local monotone clock. The clocks need no common origin.

Remember C's incarnation when starting a probe. Pass it with the
result to `View.observe`. If A heard about 1 during a probe of 0, a
miss on that probe tells A nothing about 1. A plain ACK answers one
probe. Refuting a suspicion takes a new incarnation.

## What if C leaves?

Call `Owner.leave` before an orderly shutdown. C can no longer refute
reports. Give a returning printer a fresh node ID, even at the same
address. Do the same after a crash. The host checks discovery records
and authenticates peers. The rules assume honest senders and relays.

Keep the last row for each departed node. Even a leave that arrives
before the join creates a row. Delay can be arbitrarily long. To discard
that row, first make sure the host will reject every future report for
that ID, including old copies on other nodes. A timeout cannot do that.

## What do the proofs cover?

[The proofs][history] follow a single observer. `merge_order` swaps two
deliveries and checks the final report. `Seen.stale` follows any later
sequence of probes, reports and timers. Once A hears 1, no input for 0
can change the row. [The tests][tests] put two alarms at the same time
and deliver a leave to a replacement printer.

A timer needs the host to run it. Peers can disagree about C. A report
gives no authority to change [who votes](../protocols/membership.md#4-whose-vote-counts).

The example passes the reports by hand. Next, [put the suspicion on
a probe](./gossip.md). Can A get an ACK and still miss C's news?

The suspicion rule comes from [SWIM §4.2][swim]. We follow
[Lifeguard §III, note 3][lifeguard] in letting C refute both `suspect`
and `dead`. QuorumKit adds the tie rule for `left`.

[example]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/swim/Reports.lean
[rules]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/Reports.lean
[history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/SWIM/History/Reports.lean
[tests]: https://github.com/bringhurst/quorumkit/blob/master/tests/lean/HistoryTests/SWIMReports.lean
[swim]: https://www.cs.cornell.edu/projects/Quicksilver/public_pdfs/SWIM.pdf
[lifeguard]: https://arxiv.org/abs/1707.00788
