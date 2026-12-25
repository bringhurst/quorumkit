import QuorumKit.Specification.Consensus

/-!
# Can Ada announce the same name twice?

A second message can carry a perfectly good vote. Try listing two
announcements from Ada, then give the second one to Bo.
-/

namespace HistoryTests.Consensus
open QuorumKit.Specification

private def proposed (x : String) := x = "Steve" ∨ x = "Shirley"
private def ada : Decision String String := ⟨"Ada", "Steve"⟩
private def bo : Decision String String := ⟨"Bo", "Steve"⟩

private theorem sale : Consensus proposed [bo, ada] := by
  have heard : Announcements (· = "Steve") [bo, ada] := by
    refine .tell (.tell .empty "Ada" "Steve" (by decide) ?_) "Bo" "Steve" (by decide) ?_ <;> rfl
  exact heard.consensus (fun _ h => .inl h) (fun _ _ a b => a.trans b.symm)

example : bo.value ≠ "Moon" := by
  apply sale.validity (valid := (· ≠ "Moon")) (heard := List.mem_cons_self)
  rintro x (rfl | rfl) <;> decide

example : ¬ Consensus proposed [ada, ada] := by
  intro duplicate
  exact absurd duplicate.integrity (by decide)

example : ¬ Consensus proposed [ada, ⟨"Bo", "Shirley"⟩] := by
  intro split
  exact absurd (split.agreement ada List.mem_cons_self _ (List.mem_cons_of_mem _ List.mem_cons_self))
    (by decide)

example : ¬ Consensus proposed [⟨"Bo", "Moon"⟩] := by
  intro invented
  exact absurd (invented.origin _ List.mem_cons_self) (by simp [proposed])

end HistoryTests.Consensus
