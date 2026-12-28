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

theorem check_iff (readings : List (Reading Entry)) :
    check readings = none ↔ Specification.PrefixAgreement (readings.map Reading.records) := by
  simp [check, Specification.PrefixAgreement, difference_iff]

end QuorumKit.HistoryChecks.ReplicatedLog
