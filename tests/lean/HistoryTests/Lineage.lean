import QuorumKit.Sharding.History.Lineage
import QuorumKit.HistoryChecks.Proofs.AppendResults
import QuorumKit.SegmentedLog.Requests

/-!
# Can Alice and Bob read across both children?

Alice uses key 14. Bob uses key 1. Each child records another fee at
its own offset zero. After a merge the two keys share a writer again.
The closed logs still have three distinct names.
-/

namespace HistoryTests.Lineage
open QuorumKit.Sharding
open QuorumKit.HistoryChecks.AppendResults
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

  let alice := merged.past.path 14
  let bob := merged.past.path 1
  let requests : List (AppendRecord Nat) := [⟨41, 14, ⟨7, 0, 0⟩⟩, ⟨42, 1, ⟨7, 0, 1⟩⟩]

  return checkPath (some (parent.finish.path 14)) (some (left.past.path 14)) == some true &&
    checkPath (some (parent.finish.path 1)) (some (right.past.path 1)) == some true &&
    checkPath (some (closedLeft.finish.path 14)) (some alice) == some true &&
    checkPath (some (closedRight.finish.path 1)) (some bob) == some true &&
    checkPosition alice 7 0 && checkPosition bob 7 1 &&
    checkPosition alice 8 0 && checkPosition bob 9 0 &&
    !checkPosition alice 9 0 && !checkPosition bob 8 0 &&
    retry requests (some 42) 1 == .committed ⟨7, 0, 1⟩

#guard run

-- Joining the two lists end to end gives Bob a predecessor he never had.
#guard checkPath (some [(7, 2), (9, 1)]) (some [(7, 2), (8, 1), (9, 1)]) == some false
#guard checkPath (some [(7, 2)]) none == none
#guard !checkPosition [(7, 1), (9, 1)] 7 1

end HistoryTests.Lineage
