/-!
# What if the shared voter lies?

A and B sign Steve. B and C sign Shirley. Two majorities meet at B.
Add D and ask for three names on each receipt. How many names must
now appear twice? See the argument about two sets of 2av messages
in Lamport, Byzantizing Paxos by Refinement, §3, pp. 6–7.
-/

namespace QuorumKit.Foundation

variable {α : Type u}

/-- Charge one mark to each name on either list. Only the shared names
can account for a second mark. The two lists can have different sizes. -/
theorem count_overlap (members : List α) (first second : α → Bool) :
    members.countP first + members.countP second ≤
      members.length + members.countP (fun p => first p && second p) := by
  induction members with
  | nil => simp
  | cons p rest ih =>
    cases a : first p <;> cases b : second p <;> simp [a, b] <;> omega

/-- A fixed set of at most `f` faulty identities cannot cover the overlap.
Count each member once. A signature repeated on a receipt gives one mark. -/
theorem honest_overlap (members : List α) (first second faulty : α → Bool) (f : Nat)
    (size : members.length = 3 * f + 1) (faults : members.countP faulty ≤ f)
    (left : 2 * f + 1 ≤ members.countP first) (right : 2 * f + 1 ≤ members.countP second) :
    f + 1 ≤ members.countP (fun p => first p && second p) ∧
    ∃ p ∈ members, first p = true ∧ second p = true ∧ faulty p = false := by
  have shared := count_overlap members first second
  refine ⟨by omega, ?_⟩

  -- If every shared name were faulty, at most f could appear twice.
  apply Classical.byContradiction
  intro missing
  have cover : members.countP (fun p => first p && second p) ≤ members.countP faulty := by
    apply List.countP_mono_left
    intro p member both
    obtain ⟨a, b⟩ := Bool.and_eq_true_iff.mp both
    cases bad : faulty p with
    | true => rfl
    | false => exact False.elim (missing ⟨p, member, a, b, bad⟩)
  omega

/-- In one round, an honest member can back only one value. The host
checks the authorized names and the origin of each mark before counting. -/
theorem same_round {β : Type v} (members : List α) (signed : β → α → Bool)
    (faulty : α → Bool) (f : Nat) (size : members.length = 3 * f + 1)
    (faults : members.countP faulty ≤ f)
    (once : ∀ p ∈ members, faulty p = false → ∀ x y, signed x p → signed y p → x = y)
    (x y : β) (left : 2 * f + 1 ≤ members.countP (signed x))
    (right : 2 * f + 1 ≤ members.countP (signed y)) : x = y := by
  obtain ⟨_, p, member, a, b, honest⟩ :=
    honest_overlap members (signed x) (signed y) faulty f size faults left right
  exact once p member honest x y a b

end QuorumKit.Foundation
