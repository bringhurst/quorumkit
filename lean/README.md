# Where does a Lean definition go?

A and B saved Steve at position 7. Bo saw Steve there in the committed
log. Can Ada see Shirley at the same position after a new election?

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

Line up Bo's list and Ada's. `PrefixAgreement` says one must be a
prefix of the other. `entries_agree` then rules out two names at
position 7. The readers need only their lists to spot a violation.

For [one decision](QuorumKit/Specification/Consensus.lean), use proposals
and announcements. For [a register](QuorumKit/Specification/AtomicRegister.lean),
use calls and replies. Keep vote counts, record formats and recovery
steps out of the contract.

For [storage](QuorumKit/Specification/Storage.lean), follow one order
through a change of owner. A retry can return the original receipt.
The position on it names the same sale after the move.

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
