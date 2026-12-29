import QuorumKit.Foundation.Majority

/-!
# Can two out of five choose a winner?

A and B give Alice the inspection berth. Ask C, D and E and nobody
remembers her. Ask any four and at least one of A and B must answer. Only the two
*different* phases need to overlap. See Howard, Malkhi and Spiegelman,
[Flexible Paxos](https://arxiv.org/abs/1608.06696), §§3 and 4.2.
-/

namespace QuorumKit.Paxos

abbrev Peer := UInt64

/-- Keep this configuration fixed for the life of a log. -/
structure Configuration where
  peers : List Peer
  prepareCount : Nat
  acceptCount : Nat

def Configuration.majority (peers : List Peer) : Configuration :=
  let needed := peers.length / 2 + 1
  ⟨peers, needed, needed⟩

def validCounts (size prepares accepts : Nat) : Bool :=
  decide (prepares ≤ size ∧ accepts ≤ size ∧ size < prepares + accepts)

def Configuration.valid (c : Configuration) : Bool :=
  decide c.peers.Nodup && validCounts c.peers.length c.prepareCount c.acceptCount

/-- Count the members that replied. Replaying a reply cannot add a vote. -/
def Configuration.count (c : Configuration) (replies : List Peer) : Nat :=
  c.peers.countP (replies.contains ·)

def Configuration.hasAcceptQuorum (c : Configuration) (peers : List Peer) : Bool :=
  c.valid && c.acceptCount ≤ c.count peers

theorem Configuration.intersect {c : Configuration} (valid : c.valid = true)
    {promises accepts : List Peer} (prepared : c.prepareCount ≤ c.count promises)
    (chosen : c.acceptCount ≤ c.count accepts) :
    ∃ peer ∈ promises, peer ∈ accepts := by
  have overlap := (Bool.and_eq_true_iff.mp valid).2
  simp only [validCounts, decide_eq_true_eq] at overlap
  have large : c.peers.length < c.count promises + c.count accepts := by omega

  obtain ⟨peer, _, first, second⟩ := Foundation.counts_intersect c.peers
    (promises.contains ·) (accepts.contains ·) large
  exact ⟨peer, List.contains_iff_mem.mp first, List.contains_iff_mem.mp second⟩

end QuorumKit.Paxos
