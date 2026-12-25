import QuorumKit.ABD.Server
import QuorumKit.Specification.AtomicRegister

/-!
# Where does a read fit between two writes?

Write Steve at tag 7. Bo and Charlie both read Steve. Put the two
reads just after the write of 7, in response order. Use the start
of the call to break a tie in response times. Follow the ordering
argument in Lynch and Shvartsman, §4.2.
-/

namespace QuorumKit.ABD.History
open Specification.AtomicRegister

variable {α : Type}

/-- Facts the protocol must establish before we can order a history.
An issued write has a tag even if the client never got its reply. -/
structure Labels (initial : α) (calls : List (Call α)) where
  wellFormed : WellFormed calls
  tag : Call α → Tag
  keep : Call α → Prop
  included : ∀ op, keep op → op ∈ calls
  complete : ∀ op ∈ calls, op.finish.isSome → keep op
  pending : ∀ op, keep op → op.finish = none → ∃ x, op.Writes x
  positive : ∀ w, keep w → (∃ x, w.Writes x) → Tag.initial < tag w
  unique : ∀ w, keep w → (∃ x, w.Writes x) → ∀ v, keep v → (∃ x, v.Writes x) → tag w = tag v → w = v
  origin : ∀ r ∈ calls, ∀ t value, r.access = .read (some (t, value)) →
    (tag r = Tag.initial ∧ value = initial) ∨ ∃ w, keep w ∧ w.Writes value ∧ tag w = tag r
  laterRead : ∀ a, keep a → ∀ b, keep b → a.Precedes b → ∀ reply, b.access = .read reply → tag a ≤ tag b
  laterWrite : ∀ a, keep a → ∀ b, keep b → a.Precedes b → (∃ x, b.Writes x) → tag a < tag b

namespace Labels
variable {initial : α} {calls : List (Call α)} (labels : Labels initial calls)

/-- Zero puts the write before every read of that tag. -/
private def tie (op : Call α) : Nat :=
  match op.access with
  | .write .. => 0
  | .read reply => (reply.map Prod.fst).getD op.start + 1

private def earlier (a b : Call α) : Prop :=
  tie a < tie b ∨ (tie a = tie b ∧ a.start < b.start)

private def before (a b : Call α) : Prop :=
  labels.tag a < labels.tag b ∨ (labels.tag a = labels.tag b ∧ earlier a b)

private theorem same_start {a b : Call α} (ha : a ∈ calls) (hb : b ∈ calls)
    (same : a.start = b.start) (unique : (calls.map Call.start).Nodup) : a = b := by
  obtain ⟨i, hi, rfl⟩ := List.mem_iff_getElem.mp ha
  obtain ⟨j, hj, rfl⟩ := List.mem_iff_getElem.mp hb
  have equal : (calls.map Call.start)[i]'(by simpa) = (calls.map Call.start)[j]'(by simpa) := by
    simpa using same
  have := unique.getElem_inj.mp equal
  subst j
  rfl

private theorem total (a : Call α) (ha : labels.keep a) (b : Call α) (hb : labels.keep b)
    (different : a ≠ b) : labels.before a b ∨ labels.before b a := by
  by_cases lt : labels.tag a < labels.tag b
  · exact Or.inl (Or.inl lt)
  rcases Tag.cases_le (Tag.le_of_not_lt lt) with equal | less
  · have distinct : a.start ≠ b.start := fun same => different
      (same_start (labels.included _ ha) (labels.included _ hb) same labels.wellFormed.starts)
    have order : earlier a b ∨ earlier b a := by unfold earlier; omega
    rcases order with left | right
    · exact Or.inl (Or.inr ⟨equal.symm, left⟩)
    · exact Or.inr (Or.inr ⟨equal, right⟩)
  · exact Or.inr (Or.inl less)

private theorem realTime (a : Call α) (ha : labels.keep a) (b : Call α) (hb : labels.keep b)
    (prior : a.Precedes b) : labels.before a b := by
  cases bx : b.access with
  | write _ _ => exact Or.inl (labels.laterWrite a ha b hb prior ⟨_, _, bx⟩)
  | read reply =>
    rcases Tag.cases_le (labels.laterRead a ha b hb prior reply bx) with same | earlier
    · obtain ⟨t, finished, lt⟩ := prior
      refine Or.inr ⟨same, Or.inl ?_⟩
      have later : b.start < tie b := by
        cases reply with
        | none => simp [tie, bx]
        | some pair =>
          have time := labels.wellFormed.intervals b (labels.included _ hb) pair.1
            (by simp [Call.finish, bx])
          simp only [tie, bx, Option.map_some, Option.getD_some]
          omega
      apply Nat.lt_of_le_of_lt _ later
      cases ax : a.access with
      | write _ _ => simp [tie, ax]
      | read r =>
        simp only [Call.finish, ax] at finished
        simp only [tie, ax, finished, Option.getD_some]
        omega
    · exact Or.inl earlier

private theorem previous {a b : Call α} (prior : labels.before a b) : labels.tag a ≤ labels.tag b := by
  rcases prior with lt | ⟨same, _⟩
  · exact Tag.le_of_lt lt
  · rw [same]
    exact Tag.le_refl _

private theorem reads (op : Call α) (h : op ∈ calls) (t : Nat) (value : α)
    (reply : op.access = .read (some (t, value))) :
    ReadsFrom initial labels.keep labels.before op value := by
  rcases labels.origin op h t value reply with ⟨first, initialValue⟩ | ⟨w, kept, wrote, same⟩
  · refine Or.inl ⟨initialValue, ?_⟩
    intro other ha written earlier
    have newer := labels.positive other ha written
    have le := labels.previous earlier
    rw [first] at le
    simp only [Tag.lt_iff, Tag.le_iff] at newer le
    omega

  refine Or.inr ⟨w, kept, wrote, Or.inr ⟨same, ?_⟩, ?_⟩
  · obtain ⟨_, write⟩ := wrote
    simp [earlier, tie, write, reply]
  · intro other ha written earlier
    have le := labels.previous earlier
    rw [← same] at le
    rcases Tag.cases_le le with equal | less
    · exact Or.inl (labels.unique other ha written w kept ⟨_, wrote⟩ equal)
    · exact Or.inr (Or.inl less)

/-- The total order is a witness in the protocol-independent specification. -/
theorem linearizable (evidence : Labels initial calls) : Linearizable initial calls := by
  refine ⟨evidence.wellFormed, ⟨{
    keep := evidence.keep
    before := evidence.before
    included := evidence.included
    complete := evidence.complete
    pending := evidence.pending
    strict := ?_
    transitive := ?_
    total := evidence.total
    realTime := evidence.realTime
    reads := evidence.reads
  }⟩⟩
  · intro op
    simp [before, earlier, Tag.lt_iff]
  · intro a b c ab bc
    rcases ab with ab | ⟨ab, left⟩ <;> rcases bc with bc | ⟨bc, right⟩
    · left
      simp only [Tag.lt_iff] at *
      omega
    · exact Or.inl (bc ▸ ab)
    · exact Or.inl (ab.symm ▸ bc)
    · refine Or.inr ⟨ab.trans bc, ?_⟩
      unfold earlier at *
      omega

end Labels
end QuorumKit.ABD.History
