import QuorumKit.HistoryChecks.Consensus
import QuorumKit.Specification.Consensus

/-!
# What can we learn without the ballots?

Each row gives one learner and one value. Its origin and its agreement
with every other row are exactly the two questions left after checking
learner IDs. An empty recording passes all three checks.
-/

namespace QuorumKit.HistoryChecks.Consensus
open Specification

variable {Value : Type}

def decode (announcement : Announcement Value) : Decision Nat Value :=
  ⟨announcement.learner, announcement.value⟩

private theorem repeated_iff (learners : List Nat) : repeated learners = none ↔ learners.Nodup := by
  induction learners with
  | nil => simp [repeated]
  | cons learner rest checked =>
    by_cases seen : learner ∈ rest <;> simp [repeated, seen, checked]

theorem check_iff [DecidableEq Value] (proposals : List Value)
    (announcements : List (Announcement Value)) :
    check proposals announcements = none ↔
      Specification.Consensus (· ∈ proposals) (announcements.map decode) := by
  have contract : Specification.Consensus (· ∈ proposals) (announcements.map decode) ↔
      (announcements.map Announcement.learner).Nodup ∧
      ∀ first ∈ announcements, first.value ∈ proposals ∧
        ∀ second ∈ announcements, first.value = second.value := by
    constructor
    · intro safe
      refine ⟨by simpa [List.map_map, Function.comp_def, decode] using safe.integrity, ?_⟩
      intro first member
      have heard := List.mem_map_of_mem (f := decode) member
      exact ⟨safe.origin _ heard, fun _ other => safe.agreement _ heard _ (List.mem_map_of_mem other)⟩
    · rintro ⟨once, rows⟩
      refine ⟨by simpa [List.map_map, Function.comp_def, decode] using once, ?_, ?_⟩
      · simp only [List.forall_mem_map]
        exact fun first member => (rows first member).1
      · simp only [List.forall_mem_map]
        exact fun first member => (rows first member).2

  rw [contract, ← repeated_iff]
  unfold check
  cases repeated (announcements.map Announcement.learner) <;> simp
  apply forall_congr'
  intro first
  apply imp_congr_right
  intro heard

  by_cases proposed : first.value ∈ proposals
  · simp [proposed]
  · simp [proposed]

end QuorumKit.HistoryChecks.Consensus
