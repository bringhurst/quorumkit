import QuorumKit.AtomicCommit.TwoPhase

/-!
# What goes in a replicated decision slot?

One coordinator can propose the answer for the whole transaction.
Paxos Commit gives each participant its own slot. West can propose
prepared in its slot as soon as it has saved its reservation. A new
leader that finds an empty slot in recovery proposes rejection there.

See Gray and Lamport, Consensus on Transaction Commit, §4.2. The
consensus service checks ballots, carries earlier votes forward and
returns a chosen value. Give `Transaction.pick` only chosen values
when reading the result of Paxos Commit.
-/

namespace QuorumKit.AtomicCommit

/-- The host binds one durable participant image to (transaction, group).
The participant owns the first ballot. Only its vote can start it. -/
def Participant.offer (disk : Participant) (transaction : Transaction) (group : Nat) : Option Reply :=
  if transaction.valid ∧ group ∈ transaction.groups then disk.vote.map (Reply.mk transaction group) else none

/-- Use only as the fresh input of a recovery ballot. An earlier vote
in a prepare reply takes precedence under the consensus protocol. -/
def Transaction.fallback (transaction : Transaction) (group : Nat) : Reply :=
  ⟨transaction, group, .rejected⟩

/-- A replicated coordinator opens one slot for the transaction. It
can submit its proposal once it knows the result of the vote. -/
structure Proposal where
  transaction : Transaction
  outcome : Outcome
  deriving DecidableEq, Repr

def Transaction.propose (transaction : Transaction) (inbox : List Reply) : Option Proposal := do
  return ⟨transaction, ← transaction.pick inbox⟩

end QuorumKit.AtomicCommit
