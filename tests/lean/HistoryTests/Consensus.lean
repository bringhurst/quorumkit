import QuorumKit.Specification.Consensus

/-!
# Can Alice announce the same name twice?

A second message can carry a perfectly good vote. Try listing two
announcements from Alice, then give the second one to Bob.
-/

namespace HistoryTests.Consensus
open QuorumKit.Specification

private def proposed (x : String) := x = "Steve" ∨ x = "Shirley"
private def alice : Decision String String := ⟨"Alice", "Steve"⟩
private def bob : Decision String String := ⟨"Bob", "Steve"⟩

private theorem decision : Consensus proposed [bob, alice] := by
  have heard : Announcements (· = "Steve") [bob, alice] := by
    refine .tell (.tell .empty "Alice" "Steve" (by decide) ?_) "Bob" "Steve" (by decide) ?_ <;> rfl
  exact heard.consensus (fun _ h => .inl h) (fun _ _ a b => a.trans b.symm)

example : bob.value ≠ "Gale" := by
  apply decision.validity (valid := (· ≠ "Gale")) (heard := List.mem_cons_self)
  rintro x (rfl | rfl) <;> decide

example : ¬ Consensus proposed [alice, alice] := by
  intro duplicate
  exact absurd duplicate.integrity (by decide)

example : ¬ Consensus proposed [alice, ⟨"Bob", "Shirley"⟩] := by
  intro split
  exact absurd (split.agreement alice List.mem_cons_self _ (List.mem_cons_of_mem _ List.mem_cons_self))
    (by decide)

example : ¬ Consensus proposed [⟨"Bob", "Gale"⟩] := by
  intro invented
  exact absurd (invented.origin _ List.mem_cons_self) (by simp [proposed])

end HistoryTests.Consensus
