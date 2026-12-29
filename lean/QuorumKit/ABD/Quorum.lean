import QuorumKit.Foundation.Majority

/-!
# Can Bob miss every server that answered Alice?

With five servers, three replies to a query and two to a write can
miss each other. Ask for one more reply in either phase. The shared
server carries a lower limit on the tag Bob will see. See the fixed
quorums in Lynch and Shvartsman, §4.
-/

namespace QuorumKit.ABD

structure Group where
  peers : List Nat
  queries : Nat
  propagations : Nat
  deriving DecidableEq, Repr

namespace Group

def majority (peers : List Nat) : Group :=
  let needed := peers.length / 2 + 1
  ⟨peers, needed, needed⟩

def valid (group : Group) : Bool :=
  decide (group.peers.Nodup ∧ group.queries ≤ group.peers.length ∧
    group.propagations ≤ group.peers.length ∧ group.peers.length < group.queries + group.propagations)

def count (group : Group) (peers : List Nat) : Nat :=
  group.peers.countP (peers.contains ·)

/-- A short list can still contain a duplicate or an outsider. -/
def eligible (group : Group) (peers : List Nat) : Bool :=
  group.valid && decide peers.Nodup && peers.all group.peers.contains

def enough (group : Group) (needed : Nat) (peers : List Nat) : Bool :=
  group.eligible peers && needed ≤ group.count peers

theorem intersect {group : Group} {writers readers : List Nat}
    (written : group.enough group.propagations writers = true)
    (read : group.enough group.queries readers = true) :
    ∃ peer ∈ writers, peer ∈ readers := by
  simp only [enough, eligible, Bool.and_eq_true_iff, decide_eq_true_eq, valid] at written read
  have large : group.peers.length < group.count writers + group.count readers := by omega

  obtain ⟨peer, _, saved, seen⟩ := Foundation.counts_intersect group.peers
    (writers.contains ·) (readers.contains ·) large
  exact ⟨peer, List.contains_iff_mem.mp saved, List.contains_iff_mem.mp seen⟩

end Group
end QuorumKit.ABD
