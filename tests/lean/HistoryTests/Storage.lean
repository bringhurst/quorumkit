import QuorumKit.Specification.Storage

/-!
# Did the retry charge Bo twice?

One sale at position (4, 7) can explain two replies. Try issuing the
receipt a second time. Also try giving key 14 to both groups at once.
-/

namespace HistoryTests.Storage
open QuorumKit.Specification

private def ticket : Receipt := ⟨2, ⟨4, 7⟩⟩
private def order (number : Nat) := if number = 2 then some (14, "Steve") else none

private def read (position : Position) :=
  if position = ticket.position then some (2, 14, "Steve") else none

private theorem lost : ReceiptBook order read [ticket] [] := by
  refine ⟨by decide, ?_, by simp⟩
  intro receipt issued
  have := List.mem_singleton.mp issued
  subst receipt

  exact ⟨(14, "Steve"), rfl, rfl⟩

example : ReceiptBook order read [ticket] [ticket, ticket] :=
  (lost.retry List.mem_cons_self).retry List.mem_cons_self

example : ¬ ReceiptBook order read [ticket, ticket] [] := by
  intro twice
  exact absurd twice.once (by decide)

example : ¬ UniqueOwner (fun key group : Nat => key = 14 ∧ (group = 4 ∨ group = 5)) := by
  intro both
  exact absurd (both 14 4 5 (by decide) (by decide)) (by decide)

end HistoryTests.Storage
