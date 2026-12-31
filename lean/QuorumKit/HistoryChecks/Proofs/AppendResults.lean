import QuorumKit.HistoryChecks.AppendResults
import QuorumKit.Specification.AppendResults

/-!
# What can we conclude from each observation?

A complete tape lets us ask which copy fell short. An answer about
the length needs no read. Checking the bytes needs a covering read.
-/

namespace QuorumKit.HistoryChecks.AppendResults
open Specification.AppendResults

theorem issue_iff (issue : Issue) (valid : issue.valid) (complete : issue.gap = false) :
    checkIssue issue = .pass ↔ Issued issue.offset issue.copies issue.durable := by
  simp only [checkIssue, valid, complete, Bool.not_true, Bool.false_eq_true, ite_false]
  unfold Issued
  cases found : issue.copies.find? (fun copy => issue.durable copy ≤ issue.offset) with
  | none => simpa [List.find?_eq_none] using found
  | some copy =>
    have short : issue.durable copy ≤ issue.offset := by simpa using List.find?_some found
    exact iff_of_false (by simp) fun ready =>
      Nat.not_lt_of_le short (ready copy (List.mem_of_find?_eq_some found))

theorem seal_iff (offset length : Nat) : checkSeal offset length ↔ Sealed offset length := by
  simp [checkSeal, Sealed]

theorem read_iff {Value : Type} [DecidableEq Value] (offset : Nat) (expected : Value)
    (records : List Value) :
    checkRead offset expected records ≠ some false ↔ Matches offset expected records := by
  unfold Matches checkRead
  cases records[offset]? <;> simp

theorem conflict_iff {Position Value : Type} [DecidableEq Position] [DecidableEq Value]
    (records : List (RecordedAppend Position Value)) :
    conflict records = none ↔ ∀ first ∈ records, ∀ second ∈ records,
      Consistent first.request second.request first.position second.position first.value second.value := by
  simp only [conflict, List.findSome?_eq_none_iff]
  apply forall_congr'
  rintro ⟨request, position, value⟩
  apply imp_congr_right
  intro first
  apply forall_congr'
  rintro ⟨otherRequest, otherPosition, otherValue⟩
  simp [Consistent]
  grind

theorem path_iff (source installed : List (Nat × Nat)) :
    checkPath (some source) (some installed) = some true ↔ Inherits source installed := by
  simp [checkPath, Inherits]

theorem position_iff (path : List (Nat × Nat)) (log offset : Nat) :
    checkPosition path log offset ↔ Reachable path log offset := by
  simp [checkPosition, List.any_eq_true, Reachable, checkSeal, Sealed]
  constructor
  · rintro ⟨_, length, member, rfl, covered⟩
    exact ⟨length, member, covered⟩
  · rintro ⟨length, member, covered⟩
    exact ⟨log, length, member, rfl, covered⟩

end QuorumKit.HistoryChecks.AppendResults
