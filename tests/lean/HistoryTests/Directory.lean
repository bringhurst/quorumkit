import QuorumKit.SegmentedLog.History.Directory

/-!
# What can the new coordinator change?

A voter reopens after committing a seal of seven. Try a second seal of
six and two different successors. The first roll fixes offset 31.
-/

namespace HistoryTests.Directory
open QuorumKit.SegmentedLog

private def segment : Segment := ⟨17, 2, 9, 24, 1, [1, 2, 3]⟩
private def other : Segment := ⟨17, 3, 9, 31, 2, [2, 3, 4]⟩
private def disk : Disk segment 3 Nat := { saved := List.range 7 }
private def writerState : Writer segment Nat := { issued := List.range 7, counts := fun _ => 6 }
private def active : Entry Nat := .active
private def closing := active.apply segment segment .stop
private def publish : Change Nat := .publish [⟨segment, 3, disk.saved⟩]
private def closed := closing.apply segment segment publish
private def rolled := closed.apply segment segment (.roll 2 [2, 3, 4])

example : disk.localTail.length = 7 := by decide
example : disk.freshTail segment active writerState = some (List.range 6) := by decide
example : disk.freshTail other active writerState = none := by decide
example : disk.freshTail segment closing writerState = none := by decide
example : ({ saved := [0] } : Disk segment 2 Nat).freshTail segment active writerState = none := by decide

example : active.apply segment segment publish = active := by decide
example : closing.apply segment other publish = closing := by decide
example : closing.apply segment segment (.publish []) = closing := by decide
example : closing.apply segment segment (.roll 2 [2, 3, 4]) = closing := by decide
example : closed.apply segment segment (.publish [⟨segment, 1, List.range 6⟩]) = closed := by decide
example : closed.apply segment segment (.roll 4 [1, 2, 3]) = closed := by decide
example : rolled = .sealed (List.range 7) (some other) := by decide
example : rolled.apply segment segment (.roll 1 [1, 2, 3]) = rolled := by decide

example : rolled.readSeal (List.range 8) = some disk.saved := by decide
example : rolled.readSeal (List.range 6) = none := by decide
example : rolled.readSeal (List.range 6 ++ [9]) = none := by decide

end HistoryTests.Directory
