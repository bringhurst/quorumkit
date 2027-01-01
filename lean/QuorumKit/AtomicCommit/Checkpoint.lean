import QuorumKit.AtomicCommit.Replicated

/-!
# Can east give the space to another district after a restart?

East prepared for transaction 41. West has the answer. Reopen each
participant from its own latest complete record. A yes with no saved
result still holds the reservation. A timeout cannot change that record.
See Gray and Lamport, Consensus on Transaction Commit, §3.1.

The host checks integrity and prevents rollback. The transaction ID and
ordered list of participants come from the original request. Each group
keeps its result for retries. This model never retires a transaction.
-/

namespace QuorumKit.AtomicCommit

/-- Derive the reservation from the same two fields that govern retries.
An abort frees it. A commit puts the space to its agreed use. -/
def Participant.reserved (disk : Participant) : Bool :=
  decide (disk.vote = some .prepared ∧ disk.learned = none)

structure Checkpoint where
  transaction : Transaction
  group : Nat
  vote : Option Vote
  result : Option Outcome
  deriving DecidableEq, Repr

def Participant.checkpoint (disk : Participant) (transaction : Transaction) (group : Nat) : Checkpoint :=
  ⟨transaction, group, disk.vote, disk.learned⟩

/-- A rejection elsewhere can reach this group before a prepare.
A commit always needs the local yes. -/
def Checkpoint.reopen (image : Checkpoint) (transaction : Transaction) (group : Nat) : Option Participant := do
  guard (transaction.valid ∧ group ∈ transaction.groups)
  guard (image.transaction = transaction ∧ image.group = group)
  guard (image.result = some .commit → image.vote = some .prepared)
  return ⟨image.vote, image.result⟩

/-- Only a coordinator that saved its decision can use this record to
send it again. A Paxos proposer needs the acceptors' disks for recovery. -/
def Proposal.reopenDecision (saved : Proposal) (transaction : Transaction) : Option Outcome := do
  guard (transaction.valid ∧ saved.transaction = transaction)
  return saved.outcome

end QuorumKit.AtomicCommit
