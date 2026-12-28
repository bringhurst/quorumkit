import QuorumKit.HistoryChecks.Proofs.Ownership

/-!
# Which event first breaks the handoff?

Group 7 stops at term 90. Group 9 starts at term 1. Delay an old
admission until after the stop. Drop the stop record in a separate run.
-/

namespace HistoryTests.Ownership
open QuorumKit.HistoryChecks.Ownership

private def parent : Writer := ⟨7, 5, 90⟩
private def child : Writer := ⟨9, 6, 1⟩
private def split : Transfer := ⟨25, 14, parent, child⟩
private def grants := [(14, parent), (0, parent)]
private def handoff := [Event.retire split, .commit split, .activate split]

#guard check grants handoff == none
#guard check grants (handoff ++ [.accept 14 child, .accept 0 parent]) == none
#guard check grants (handoff ++ [.accept 14 parent]) == some ⟨3, .stale⟩
#guard check grants [.activate split] == some ⟨0, .wrongMove⟩
#guard check ((14, child) :: grants) [] == some ⟨0, .overlap⟩
#guard check grants [.retire split, .accept 14 child] == some ⟨1, .stale⟩
#guard check grants [.gap, .commit split, .activate split] == some ⟨0, .missing⟩
#guard check grants [.retire split, .commit { split with operation := 26 }] == some ⟨1, .wrongMove⟩
#guard check grants (handoff ++ [.activate split]) == some ⟨3, .wrongMove⟩

end HistoryTests.Ownership
