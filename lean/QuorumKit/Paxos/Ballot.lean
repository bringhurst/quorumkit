/-!
# What identifies a proposal?

Each proposer gives each attempt a unique positive ballot. Within one slot
that ballot names exactly one value. A leader can use that ballot for Steve in
slot 1 and Shirley in slot 2. See Lamport, *Paxos Made Simple*, §§2.2 and 3.
-/

namespace QuorumKit.Paxos

abbrev Ballot := UInt64
abbrev Slot := Nat

/-- Peer zero owns ballots 1, 4 and 7 in a group of three. Both the
leader and the voters number the peers from zero. -/
def Ballot.owner (size : Nat) (b : Ballot) : UInt64 :=
  UInt64.ofNat ((b.toNat - 1) % size)

/-- B has promised ballot 5. A must skip to 7. Lay the numbers out in
rows of `width` ballots and look in A's column. If the current row is
spent, try the next one. -/
def Ballot.candidate (width column floor : Nat) : Nat :=
  let first := column + width * (floor / width) + 1
  if floor < first then first else first + width

/-- Check the column and the last ballot before converting to 64 bits.
Zero means the caller cannot start a ballot. -/
def Ballot.next (width column : Nat) (floor : Ballot) : Ballot :=
  let n := Ballot.candidate width column floor.toNat
  if column < width ∧ n < UInt64.size then UInt64.ofNat n else 0

structure Vote (α : Type) where
  ballot : Ballot
  value : α
  deriving DecidableEq, Repr

end QuorumKit.Paxos
