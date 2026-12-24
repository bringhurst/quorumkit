import QuorumKit.ABD.Server
import QuorumKit.Specification.AtomicRegister

/-!
# Where does a read fit between two writes?

Write Steve at tag 7. Bo and Charlie both read Steve. Put the two
reads just after the write of 7, in invocation order. Either reader
could have finished first if they overlapped. Follow the ordering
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
  | .read .. => op.start + 1

private def before (a b : Call α) : Prop :=
  labels.tag a < labels.tag b ∨ (labels.tag a = labels.tag b ∧ tie a < tie b)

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
  · rcases Nat.lt_trichotomy (tie a) (tie b) with earlier | tied | later
    · exact Or.inl (Or.inr ⟨equal.symm, earlier⟩)
    · exfalso
      apply different
      cases ax : a.access <;> cases bx : b.access <;> simp [tie, ax, bx] at tied
      · exact same_start (labels.included _ ha) (labels.included _ hb) tied labels.wellFormed.starts
      · exact labels.unique a ha ⟨_, _, ax⟩ b hb ⟨_, _, bx⟩ equal.symm
    · exact Or.inr (Or.inr ⟨equal, later⟩)
  · exact Or.inr (Or.inl less)

private theorem realTime (a : Call α) (ha : labels.keep a) (b : Call α) (hb : labels.keep b)
    (prior : a.Precedes b) : labels.before a b := by
  cases bx : b.access with
  | write _ _ => exact Or.inl (labels.laterWrite a ha b hb prior ⟨_, _, bx⟩)
  | read reply =>
    rcases Tag.cases_le (labels.laterRead a ha b hb prior reply bx) with same | earlier
    · obtain ⟨t, finished, lt⟩ := prior
      have start := labels.wellFormed.intervals a (labels.included _ ha) t finished
      refine Or.inr ⟨same, ?_⟩
      cases ax : a.access <;> simp [tie, ax, bx] <;> omega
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
    simp [tie, write, reply]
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
    simp [before, Tag.lt_iff]
  · intro a b c ab bc
    rcases ab with ab | ⟨ab, left⟩ <;> rcases bc with bc | ⟨bc, right⟩
    · left
      simp only [Tag.lt_iff] at *
      omega
    · exact Or.inl (bc ▸ ab)
    · exact Or.inl (ab.symm ▸ bc)
    · exact Or.inr ⟨ab.trans bc, Nat.lt_trans left right⟩

end Labels
end QuorumKit.ABD.History
