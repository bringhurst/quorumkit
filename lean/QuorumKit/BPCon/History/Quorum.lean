import QuorumKit.BPCon.History.PCon
import QuorumKit.BPCon.Quorum
import QuorumKit.Foundation.Overlap

/-!
# Which voters take part in PCon?

B can sign for both applicants. Erase B from ABC and BCD. The two
remaining lists still meet at C. Only the proof gets to erase names.
See Lamport, *Byzantizing Paxos by Refinement*, §§3 and 8.
-/

namespace QuorumKit.BPCon.History

/-- Fix the faulty identities for the entire run. Include every real
voter in the model, even if fewer than `faults` identities misbehave. -/
structure View (group : Roster) where
  valid : group.valid = true
  faulty : Peer → Bool
  few : group.peers.countP faulty ≤ group.faults

namespace View

variable {group : Roster} (view : View group) {left right names : List Peer}

def real (names : List Peer) : List Peer := names.filter fun p => !view.faulty p

private theorem counted {n : Nat} (enough : group.check n names = true) :
    n ≤ group.peers.countP names.contains :=
  of_decide_eq_true (Bool.and_eq_true_iff.mp enough).2

include view in
theorem overlap (a : group.quorum left = true) (b : group.quorum right = true) :
    ∃ p ∈ left, p ∈ right ∧ view.faulty p = false := by
  have size := (of_decide_eq_true view.valid).2
  obtain ⟨_, p, _, first, second, honest⟩ := Foundation.honest_overlap
    group.peers left.contains right.contains view.faulty group.faults size view.few (counted a) (counted b)
  exact ⟨p, List.contains_iff_mem.mp first, List.contains_iff_mem.mp second, honest⟩

/-- A PCon quorum contains all real voters from some BPCon quorum. Two
such sets meet at a real voter even if the faulty voters disagree. -/
def abstractGroup : PCon.Group where
  quorum peers := ∃ names, group.quorum names = true ∧ view.real names ⊆ peers
  meet := by
    rintro x y ⟨a, first, inX⟩ ⟨b, second, inY⟩
    obtain ⟨p, left, right, honest⟩ := view.overlap first second
    exact ⟨p, inX (by simp [real, left, honest]), inY (by simp [real, right, honest])⟩

theorem project (enough : group.quorum names = true) :
    view.abstractGroup.quorum (view.real names) :=
  ⟨names, enough, List.Subset.refl _⟩

/-- A witness set can be too small to decide. It still contains one
real sender whose statement we can use to justify an earlier permission. -/
theorem witness (enough : group.witnesses names = true) :
    ∃ p ∈ names, view.faulty p = false := by
  apply Classical.byContradiction
  intro missing
  have small : group.peers.countP names.contains ≤ group.peers.countP view.faulty := by
    apply List.countP_mono_left
    intro p _ present
    cases bad : view.faulty p with
    | true => rfl
    | false => exact False.elim (missing ⟨p, List.contains_iff_mem.mp present, bad⟩)
  exact Nat.not_succ_le_self _ (Nat.le_trans (counted enough) (Nat.le_trans small view.few))

end View
end QuorumKit.BPCon.History
