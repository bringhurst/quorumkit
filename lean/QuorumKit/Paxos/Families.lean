import QuorumKit.Paxos.Learner
import QuorumKit.Paxos.Proposer

/-!
# What if A and D share a power cord?

Put ABC upstairs and DEF downstairs. Prepare with either floor. Choose
an order with AD, BE or CF. Pull the plug on AD. B and E can choose an
order in an open ballot. Who can get a fresh ballot through prepare?

See Howard, Malkhi and Spiegelman, [Flexible Paxos](https://arxiv.org/abs/1608.06696),
§4.3, Figure 3. Each list below names the smallest sets that suffice.
Any larger set containing one of them also works.
-/

namespace QuorumKit.Paxos

/-- Bit zero names the first peer. Use increasing mask order so each
policy has one representation. Keep the same policy for the whole log. -/
structure Families where
  size : Nat
  prepares : List UInt64
  accepts : List UInt64
  deriving DecidableEq, Repr

namespace Families

variable (c : Families)

def peers : List Peer := (List.range (min c.size 64)).map UInt64.ofNat

def members (mask : UInt64) : List Peer :=
  c.peers.filter fun peer => mask &&& ((1 : UInt64) <<< peer) != 0

/-- A list containing both AD and ADE gives E a misleading role.
Reject the redundant mask. Limit each phase to 64 masks. -/
private def minimal (masks : List UInt64) : Bool :=
  !masks.isEmpty && masks.length ≤ 64 && decide (masks.Pairwise (· < ·)) &&
  masks.all fun a => a != 0 && a.toNat < 2 ^ c.size &&
    masks.all fun b => a == b || a &&& b != a

/-- Check every prepare against every way to choose a value. Two
prepare sets can be disjoint. So can two accept sets. -/
def valid : Bool :=
  0 < c.size && c.size ≤ 64 && c.minimal c.prepares && c.minimal c.accepts &&
  c.prepares.all fun row => c.accepts.all fun column =>
    (c.members row).any fun peer => (c.members column).contains peer

/-- Each named voter has to answer. Replaying B cannot stand in for E. -/
def covers (masks : List UInt64) (replies : List Peer) : Bool :=
  masks.any fun mask => (c.members mask).all replies.contains

theorem intersect {c : Families} (valid : c.valid = true) {promises votes : List Peer}
    (prepared : c.covers c.prepares promises = true) (chosen : c.covers c.accepts votes = true) :
    ∃ peer ∈ promises, peer ∈ votes := by
  obtain ⟨row, first, asked⟩ := List.any_eq_true.mp prepared
  obtain ⟨column, second, voted⟩ := List.any_eq_true.mp chosen
  have rows := (Bool.and_eq_true_iff.mp valid).2
  have columns := List.all_eq_true.mp rows row first
  obtain ⟨peer, upstairs, across⟩ := List.any_eq_true.mp (List.all_eq_true.mp columns column second)
  exact ⟨peer, List.contains_iff_mem.mp (List.all_eq_true.mp asked peer upstairs),
    List.contains_iff_mem.mp (List.all_eq_true.mp voted peer (List.contains_iff_mem.mp across))⟩

variable {α : Type}

/-- Use the same highest vote as the count rule. Check every responder,
including those outside the first complete prepare set. -/
def propose (ballot : Ballot) (replies : List (Promise α)) (fresh : α) : Option (Vote α) :=
  let current := replies.all fun r => r.ballot == ballot && c.peers.contains r.peer
  if c.valid && ballot != 0 && current && c.covers c.prepares (replies.map Promise.peer) then
    let best := highest (replies.filterMap Promise.accepted)
    some ⟨ballot, (best.map Vote.value).getD fresh⟩
  else none

def learned [DecidableEq α] (proposal : Vote α) (replies : List (Peer × Vote α)) : Bool :=
  c.valid && proposal.ballot != 0 && c.covers c.accepts (supporters proposal replies)

end Families
end QuorumKit.Paxos
