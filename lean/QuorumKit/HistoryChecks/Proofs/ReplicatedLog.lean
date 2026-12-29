import QuorumKit.HistoryChecks.ReplicatedLog
import QuorumKit.Specification.ReplicatedLog

/-!
# Where does the comparison stop?

Each matching head advances the position by one. Running out of entries
on either side proves that the shorter list is a prefix of the longer.
-/

namespace QuorumKit.HistoryChecks.ReplicatedLog
variable {Entry : Type} [DecidableEq Entry]

theorem difference_iff (position : Nat) (left right : List Entry) :
    difference position left right = none ↔ left <+: right ∨ right <+: left := by
  induction left generalizing position right with
  | nil => simp [difference]
  | cons first rest compareRest =>
    cases right with
    | nil => simp [difference]
    | cons second tail =>
      by_cases same : first = second
      · simp [difference, same, compareRest]
      · simp [difference, same, Ne.symm same]

/-- A reported offset names two different entries. The reader can also
check that all earlier entries agreed. Generalize the initial position so
that stripping two equal heads advances the offset by exactly one. -/
theorem first_difference {position offset : Nat} {left right : List Entry}
    (found : difference position left right = some offset) :
    ∃ i x y, offset = position + i ∧ left[i]? = some x ∧ right[i]? = some y ∧
      x ≠ y ∧ ∀ j < i, left[j]? = right[j]? := by
  induction left generalizing position right with
  | nil => simp [difference] at found
  | cons a rest ih =>
    cases right with
    | nil => simp [difference] at found
    | cons b tail =>
      by_cases same : a = b
      · subst b
        simp only [difference, ite_true] at found
        obtain ⟨i, x, y, index, first, second, different, before⟩ := ih found

        -- The mismatch lies in the tails. Restore the common head and
        -- shift its index back into the two original lists.
        refine ⟨i + 1, x, y, by omega, first, second, different, ?_⟩
        intro j earlier
        cases j with
        | zero => rfl
        | succ k => exact before k (Nat.lt_of_succ_lt_succ earlier)
      · simp [difference, same] at found
        exact ⟨0, a, b, found.symm, rfl, rfl, same, by simp⟩

theorem check_iff (readings : List (Reading Entry)) :
    check readings = none ↔ Specification.PrefixAgreement (readings.map Reading.records) := by
  simp [check, Specification.PrefixAgreement, difference_iff]

end QuorumKit.HistoryChecks.ReplicatedLog
