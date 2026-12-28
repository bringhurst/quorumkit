import QuorumKit.Sharding.History.Lineage
import QuorumKit.HistoryChecks.Proofs.AppendReceipts
import QuorumKit.SegmentedLog.Orders

/-!
# Can Ada and Bo read across both children?

Ada owns key 14. Bo owns key 1. Each child sells one more name at
its own offset zero. After a merge the two keys share a writer again.
The closed logs still have three distinct names.
-/

namespace HistoryTests.Lineage
open QuorumKit.Sharding
open QuorumKit.HistoryChecks.AppendReceipts
open QuorumKit.SegmentedLog

private def parent : Range 16 := { keys := ⟨12, 4⟩, tip := (7, 2) }
private def west : Range 16 := ⟨⟨12, 0⟩, (8, 0), parent.finish, some 40⟩
private def east : Range 16 := ⟨⟨0, 4⟩, (9, 0), parent.finish, some 40⟩

#guard parent.divide 40 8 9 == some (west, east)
#guard (parent.divide 40 7 9).isNone
#guard (west.merge { east with birth := some 41 } 10).isNone
#guard (west.merge { east with past := .root } 10).isNone
#guard (west.merge east 7).isNone

private def run : Bool := Id.run do
  let some (left, right) := parent.divide 40 8 9 | return false
  let closedLeft := { left with tip := (8, 1) }
  let closedRight := { right with tip := (9, 1) }
  let some merged := closedLeft.merge closedRight 10 | return false

  let ada := merged.past.path 14
  let bo := merged.past.path 1
  let orders : List (Sale Nat) := [⟨41, 14, ⟨7, 0, 0⟩⟩, ⟨42, 1, ⟨7, 0, 1⟩⟩]

  return checkPath (some (parent.finish.path 14)) (some (left.past.path 14)) == some true &&
    checkPath (some (parent.finish.path 1)) (some (right.past.path 1)) == some true &&
    checkPath (some (closedLeft.finish.path 14)) (some ada) == some true &&
    checkPath (some (closedRight.finish.path 1)) (some bo) == some true &&
    checkPosition ada 7 0 && checkPosition bo 7 1 &&
    checkPosition ada 8 0 && checkPosition bo 9 0 &&
    !checkPosition ada 9 0 && !checkPosition bo 8 0 &&
    retry orders (some 42) 1 == .receipt ⟨7, 0, 1⟩

#guard run

-- Concatenating independent logs gives Bo a predecessor he never had.
#guard checkPath (some [(7, 2), (9, 1)]) (some [(7, 2), (8, 1), (9, 1)]) == some false
#guard checkPath (some [(7, 2)]) none == none
#guard !checkPosition [(7, 1), (9, 1)] 7 1

end HistoryTests.Lineage
