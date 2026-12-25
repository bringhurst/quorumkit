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

/-- Every accept set meets at least one prepare set. A learner can
therefore trace a choice to a real voter, even if every reply was lost. -/
theorem voter {c : Families} (check : c.valid = true) {votes : List Peer}
    (chosen : c.covers c.accepts votes = true) : ∃ peer, peer ∈ votes := by
  have prepared : c.covers c.prepares c.peers = true := by
    cases rows : c.prepares with
    | nil => simp [valid, minimal, rows] at check
    | cons row rest =>
      refine List.any_eq_true.mpr ⟨row, List.mem_cons_self, List.all_eq_true.mpr ?_⟩
      intro peer present
      exact List.contains_iff_mem.mpr (List.mem_filter.mp present).1

  obtain ⟨peer, _, present⟩ := intersect check prepared chosen
  exact ⟨peer, present⟩

/-- A host checks every pair of sets once when it opens the group. -/
structure Checked where
  group : Families
  valid : group.valid = true

variable {α : Type}

/-- Use the same highest vote as the count rule. Check every responder,
including those outside the first complete prepare set. -/
def Checked.propose (policy : Checked) (ballot : Ballot) (replies : List (Promise α)) (fresh : α) :
    Option (Vote α) :=
  let group := policy.group
  let current := replies.all fun r => r.ballot == ballot && group.peers.contains r.peer
  if ballot != 0 && current && group.covers group.prepares (replies.map Promise.peer) then
    let best := highest (replies.filterMap Promise.accepted)
    some ⟨ballot, (best.map Vote.value).getD fresh⟩
  else none

def propose (ballot : Ballot) (replies : List (Promise α)) (fresh : α) : Option (Vote α) :=
  if valid : c.valid then Checked.propose ⟨c, valid⟩ ballot replies fresh else none

theorem proposal_source {c : Families} {replies : List (Promise α)} {fresh : α} {p : Vote α}
    (issued : c.propose p.ballot replies fresh = some p) :
    c.covers c.prepares (replies.map Promise.peer) = true ∧
    p.value = ((highest (replies.filterMap Promise.accepted)).map Vote.value).getD fresh := by
  unfold propose at issued
  split at issued <;> try contradiction
  simp [Checked.propose] at issued
  exact ⟨issued.1.2, (congrArg Vote.value issued.2).symm⟩

def learned [DecidableEq α] (proposal : Vote α) (replies : List (Peer × Vote α)) : Bool :=
  c.valid && proposal.ballot != 0 && c.covers c.accepts (supporters proposal replies)

end Families
end QuorumKit.Paxos
