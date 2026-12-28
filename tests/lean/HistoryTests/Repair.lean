import QuorumKit.Placement.History.Repair

/-!
# What does the planner find after adding D?

Put A through D in separate zones. Approve the loss of any one voter,
host or zone. Give D to two planners, then lose the reply that made
D a voter. The next leader must recognize the four-voter entry.
-/

namespace HistoryTests.Repair
open QuorumKit.Placement

private def store (number : Nat) : Store := ⟨number, ⟨number, 1, number, false⟩, 8, 1⟩
private def original : View := ⟨7, 90, 25, [store 1, store 2, store 3], none, none⟩

private def losses : List Outage := [1, 2, 3, 4].flatMap fun number =>
  [{ voters := [number] }, { hosts := [number] }, { zones := [number] }]

private def move : Plan := ⟨41, original, 3, store 4, ⟨3, 2, 2, 8⟩, losses⟩
private def rival := { move with operation := 42, original.group := 8 }
private def spare : Slot := { spare := store 4 }
private def held := spare.reserve move
private def journal : Journal := { plan := move }
private def learner : Learner := ⟨41, 4, 103⟩

#guard move.approved && rival.approved
#guard held.owner == some move
#guard (held.reserve rival).owner == some move
#guard ((spare.reserve rival).reserve move).owner == some rival
#guard ({ journal with plan := rival }.review held rival.original none 103).isNone
#guard (journal.review spare original none 103).isNone
#guard journal.review held original none 103 == some .startLearner
#guard journal.review held original (some learner) 104 == some .copy
#guard (journal.review held original (some { learner with operation := 42 }) 103).isNone

-- D replaces A in zone 1. Losing that zone costs one seat at either
-- end of the move. The group of four loses two seats and its majority.
private def crowded := { move with remove := 1, spare.host.zone := 1 }
private def zoneLoss : Outage := { zones := [1] }

#guard zoneLoss.quorum crowded.original.voters
#guard zoneLoss.quorum crowded.replacement
#guard !zoneLoss.quorum crowded.expanded
#guard !crowded.approved
#guard !(View.survives { original with joining := some crowded.expanded } zoneLoss)
#guard !({ move with spare.free := 7 } : Plan).approved

-- Stop before and after each entry, including both joint configurations.
private def checkCut (progress : Nat) : Bool := Id.run do
  let saved := { journal with progress }
  let some current := (original :: move.changes)[progress]? | return false
  let some next := move.changes[progress]? | return false
  let expected := if current.joining.isSome then Action.waitForGroup else .change current next
  let reopened := { saved with progress := progress + 1 }

  return saved.review held current (some learner) 103 == some expected &&
    saved.review held next (some learner) 103 == some (.record reopened) &&
    (saved.review spare next (some learner) 103).isNone

#guard (List.range 4).all checkCut

-- At progress two D can replace C. Equal voter names at a later index
-- or a different term require a new approval.
private def promoted := { journal with progress := 2 }
private def four : View := ⟨7, 90, 27, move.expanded, none, some 41⟩
private def shrinking : View := { four with index := 28, joining := some move.replacement }
private def finalView : View := ⟨7, 90, 29, move.replacement, none, some 41⟩

-- Raft can finish a joint change before the planner reopens. Save the
-- matching receipt before asking for another change or retiring C.
private def removed := { journal with progress := 4 }

#guard journal.review held four (some learner) 103 == some (.record promoted)
#guard promoted.review held finalView (some learner) 103 == some (.record removed)
#guard (journal.review held finalView (some learner) 103).isNone
#guard (journal.review held { four with operation := some 42 } (some learner) 103).isNone
#guard (journal.review held { four with index := 31 } (some learner) 103).isNone
#guard (journal.review spare four (some learner) 103).isNone

#guard promoted.review held four (some learner) 103 == some (.change four shrinking)
#guard (promoted.review held { four with index := 31 } (some learner) 103).isNone
#guard (promoted.review held { four with term := 91 } (some learner) 103).isNone
#guard (journal.review held { original with index := 29 } (some learner) 103).isNone
#guard removed.review held finalView (some learner) 103 == some .retire

-- A planner checking only voter names would remove C at the stale index.
#guard four.voters == ({ four with index := 31 } : View).voters

end HistoryTests.Repair
