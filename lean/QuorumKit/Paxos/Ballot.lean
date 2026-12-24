/-!
# What identifies a proposal?

The shop assigns each attempt a unique positive ballot. Within one slot
that ballot names exactly one value. Two slots can share a ballot and sell
different names. See Lamport, *Paxos Made Simple*, §§2.2 and 3.
-/

namespace QuorumKit.Paxos

abbrev Ballot := UInt64
abbrev Slot := Nat

structure Vote (α : Type) where
  ballot : Ballot
  value : α
  deriving DecidableEq, Repr

end QuorumKit.Paxos
