import QuorumKit.BPCon.History.Justification

/-!
# Which notebook do we need?

A reports Steve at ballot two. B and C report no vote. D voted later.
Can D's notebook help even though the coordinator uses ABC for the vote
check? Try losing D's page, then bring it back with a later approval.
-/

namespace HistoryTests.Justification
open QuorumKit.BPCon

private def registry : Roster := ⟨[0, 1, 2, 3], 1⟩
private def view : History.View registry := ⟨by decide, (· == 1), by decide⟩

example : registry.quorum [0, 1, 2] = true := by decide
example : registry.quorum [0, 1, 1] = false := by decide
example : registry.quorum [0, 1, 2, 4] = false := by decide
example : registry.witnesses [0, 1] = true := by decide
example : registry.witnesses [1, 1] = false := by decide
example : (Roster.mk [0, 1, 2] 1).valid = false := by decide
example : (Roster.mk [0, 1, 2, 2] 1).valid = false := by decide

example : view.abstractGroup.quorum [0, 2] := view.project (names := [0, 1, 2]) (by decide)
example : ∃ p ∈ [0, 1, 2], p ∈ [1, 2, 3] ∧ view.faulty p = false :=
  view.overlap (by decide) (by decide)

private def blank (p : Peer) : Report String := ⟨p, 5, none, []⟩
private def a : Report String := ⟨0, 5, some ⟨2, "Steve"⟩, [⟨2, "Steve"⟩]⟩
private def b := blank 1
private def c := blank 2
private def d : Report String := ⟨3, 5, some ⟨3, "Steve"⟩, [⟨4, "Steve"⟩]⟩

-- A leader can clear both names on three blank pages. B cannot turn a
-- fabricated vote and its own approval into permission for Shirley.
private def clear (pages : List (Report String)) (earlier : Option Ballot) (name : String) :=
  (Justification.mk pages earlier).check registry 5 name

example : clear [blank 0, b, c] none "Steve" = true := by decide
example : clear [blank 0, b, c] none "Shirley" = true := by decide
example : clear [blank 0, b] none "Steve" = false := by decide
example : clear [a, b, c] none "Steve" = false := by decide
example : clear [blank 0, { b with ballot := 4 }, c] none "Steve" = false := by decide

private def lie : Report String := ⟨1, 5, some ⟨4, "Shirley"⟩, [⟨4, "Shirley"⟩]⟩
example : clear [blank 0, lie, c] (some 4) "Shirley" = false := by decide
example : clear [blank 0, lie, lie, c] (some 4) "Shirley" = false := by decide

-- D can't join ABC at the cited ballot. A and D can still meet (b′).
example : d.fits 2 "Steve" = false := by decide
example : clear [a, b, c] (some 2) "Steve" = false := by decide
example : clear [a, b, c, d] (some 2) "Steve" = true := by decide
example : clear [a, b, c, d] (some 2) "Shirley" = false := by decide
example : clear [a, b, c, d] (some 1) "Steve" = false := by decide
example : clear [a, b, c, d] (some 5) "Steve" = false := by decide

private def change (old : List (Choice String)) :=
  clear [a, b, c, { d with approvals := old }] (some 2) "Steve"

example : change [⟨1, "Steve"⟩] = false := by decide
example : change [⟨4, "Shirley"⟩] = false := by decide
example : change [⟨5, "Steve"⟩] = false := by decide
example : change [⟨2, "Steve"⟩, ⟨4, "Steve"⟩] = false := by decide
example : change [⟨2, "Shirley"⟩, ⟨4, "Steve"⟩] = true := by decide

-- The proof can discard B's whole report. It needs a link to the
-- abstract history for A, C and D only.
example {sent : History.PCon.Sends String}
    (real : ∀ row ∈ [a, c, d], History.Genuine sent 5 row) :
    History.PCon.Enabled view.abstractGroup (· = "Steve") sent (.permit 5 "Steve") := by
  refine view.permits (proof := ⟨[a, b, c, d], some 2⟩) ?_ ?_ (by decide)
  · rfl
  intro row listed honest
  simp at listed
  rcases listed with rfl | rfl | rfl | rfl
  · exact real _ (by decide)
  · exact absurd honest (by decide)
  · exact real _ (by decide)
  · exact real _ (by decide)

end HistoryTests.Justification
