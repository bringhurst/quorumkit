# Where does a Lean definition go?

The north office and the front desk saved Steve at position 7. Bob
saw Steve there in the committed log. Can Alice see Shirley at the
same position after a new election?

| Question | Module | Inputs |
| --- | --- | --- |
| Do two majorities share a voter? | [Foundation.Majority](QuorumKit/Foundation/Majority.lean) | A list and two ways to mark its members |
| Can the two readers disagree? | [Specification.ReplicatedLog](QuorumKit/Specification/ReplicatedLog.lean) | The lists the readers saw |
| Which votes can A count? | [Raft.Configuration](QuorumKit/Raft/Configuration.lean) | A's voter lists and votes |
| Why do the readers agree after a new election? | [Raft.History.Commit.CommitAgreement](QuorumKit/Raft/History/Commit/CommitAgreement.lean) | An execution of Raft |

## Foundation: what can I prove about the inputs?

Mark two names on a list of three. Do it again. At least one position
has two marks. `majorities_intersect` proves this for any list and
two strict majorities. The caller decides what a mark means.

Keep shared operations and their lemmas together. For example,
[BigEndian](QuorumKit/Foundation/BigEndian.lean) proves that a number
that fits in a field survives a round trip. Each protocol decides
which fields to put on disk.

## Specification: what can a caller observe?

Line up Bob's list and Alice's. `PrefixAgreement` says one must be a
prefix of the other. `entries_agree` then rules out two names at
position 7. The readers need only their lists to spot a violation.

For [one decision](QuorumKit/Specification/Consensus.lean), use proposals
and announcements. For [a register](QuorumKit/Specification/AtomicRegister.lean),
use calls and replies. Keep vote counts, record formats and recovery
steps out of the contract.

For [storage](QuorumKit/Specification/Storage.lean), follow one request
through a change of owner. A retry can return the original receipt.
The position on it names the same charge after the move.

## What does a group own?

[Sharding](QuorumKit/Sharding/Map.lean) assigns ranges to groups. A
`RangeMap` covers the token space. One group can serve many ranges.
[Routing](QuorumKit/Sharding/Routing.lean) checks the generation of
the assignment and the group's term when a request arrives.

[Placement](QuorumKit/Placement/Selection.lean) picks stores on distinct
hosts. [SegmentedLog](QuorumKit/SegmentedLog/Active.lean) tracks one
segment and its copies. [AtomicCommit](QuorumKit/AtomicCommit/TwoPhase.lean)
records the decision of a transaction across groups.

## Can a recorded order explain a register read?

[The checker](QuorumKit/HistoryChecks/AtomicRegister.lean) takes a starting
value, calls and an order of start positions. It checks the order one
step at a time. [The proof](QuorumKit/HistoryChecks/Proofs/AtomicRegister.lean)
uses the last write at each step to build an `Account`. `check_iff` also
shows that every order with such an account passes.

[The ABD proof](QuorumKit/ABD/History/Linearizability.lean) finds an
order from quorum replies and tags. Both proofs reach `Linearizable`
for the same caller contract. Only the host knows whether a recording
includes every call and preserves event order.

For [a log](QuorumKit/HistoryChecks/Proofs/ReplicatedLog.lean), compare
committed lists from one origin. For [one decision](QuorumKit/HistoryChecks/Proofs/Consensus.lean),
compare the announcements to correct learners with the proposals. Each
`check_iff` proves both answers against the corresponding specification.
Run `lake build HistoryTests.Readers` for examples without a protocol.

[Move a district](examples/storage/District.lean) with the model directory,
C++ Raft groups or the Java simulator. [Replay its saved observations](examples/history_checks/Recordings.lean)
without a live group. `AppendResults` checks each saved result against
the disk writes, seal, reads and path through the logs. `Ownership` checks
all grants and accepted writes, including a move with no requests.
Both proof paths use the contracts in [Specification](QuorumKit/Specification/).

Checker rules can import `Foundation` and other checker rules. Checker
proofs can also import `Specification`. Keep the protocol and checker
paths separate. Import every checker proof in `HistoryChecks.Proofs`.

## History: why does this protocol meet the contract?

[Raft](QuorumKit/Raft/History/Commit/CommitAgreement.lean) follows a
committed prefix across terms. [Paxos](QuorumKit/Paxos/History/Log.lean)
checks each slot in a consecutive run of decisions. [Zab](QuorumKit/Zab/History.lean)
follows deliveries in one synchronized epoch. All three prove
`PrefixAgreement`. A reader still needs a separate argument for freshness.

Some questions belong to one protocol. [SWIM](QuorumKit/SWIM/History.lean)
checks that an old timer cannot end a new probe. Its proof needs only
[the probe rules](QuorumKit/SWIM/Probe.lean).

`Foundation` and `Specification` stand on their own. Executable rules
can import `Foundation`. A protocol's history can import both and the
rules of that protocol. [The import audit](../tests/lean/axiom_audit.lean)
checks every module under `QuorumKit` when you run `./test.sh` from the
repository root.
