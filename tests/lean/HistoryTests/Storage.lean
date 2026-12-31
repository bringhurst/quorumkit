import QuorumKit.Specification.Storage

/-!
# Did the retry charge Bob twice?

One charge at position (4, 7) can explain two replies. Try saving two
results for the same request or giving key 14 to both groups at once.
-/

namespace HistoryTests.Storage
open QuorumKit.Specification

private def result : AppendResult := ⟨2, ⟨4, 7⟩⟩
private def request (number : Nat) := if number = 2 then some (14, "Steve") else none

private def read (position : Position) :=
  if position = result.position then some (2, 14, "Steve") else none

private theorem lost : SavedResults request read [result] [] := by
  refine ⟨by decide, ?_, by simp⟩
  intro entry issued
  have := List.mem_singleton.mp issued
  subst entry

  exact ⟨(14, "Steve"), rfl, rfl⟩

example : SavedResults request read [result] [result, result] :=
  (lost.retry List.mem_cons_self).retry List.mem_cons_self

example : ¬ SavedResults request read [result, result] [] := by
  intro twice
  exact absurd twice.once (by decide)

example : ¬ UniqueOwner (fun key group : Nat => key = 14 ∧ (group = 4 ∨ group = 5)) := by
  intro both
  exact absurd (both 14 4 5 (by decide) (by decide)) (by decide)

end HistoryTests.Storage
