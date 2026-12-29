import QuorumKit.SegmentedLog.History.Active

/-!
# Which ACK lets Alice print the seventh receipt?

Let C fall one record behind A and B. A duplicate from B and an ACK
from the previous segment should both leave the count at six.
-/

namespace HistoryTests.Active
open QuorumKit.SegmentedLog

private def segment : Segment := ⟨17, 2, 9, 24, 1, [1, 2, 3]⟩
private def earlier : Segment := { segment with generation := 8 }
private def start : Writer segment Nat := { issued := List.range 7 }
private def before := ((start.hear ⟨segment, 1, 7⟩).hear ⟨segment, 2, 7⟩).hear ⟨segment, 3, 6⟩

example : before.committed = 6 := by decide
example : (before.hear ⟨segment, 2, 7⟩).committed = 6 := by decide
example : (before.hear ⟨segment, 3, 5⟩).committed = 6 := by decide
example : (before.hear ⟨segment, 3, 8⟩).committed = 6 := by decide
example : (before.hear ⟨earlier, 3, 7⟩).committed = 6 := by decide
example : (before.hear ⟨segment, 4, 7⟩).committed = 6 := by decide
example : (before.hear ⟨segment, 3, 7⟩).committed = 7 := by decide

private def disk : Disk segment 3 Nat := { saved := List.range 6 }
private def frame : Frame Nat := ⟨segment, 6, 6⟩
private def staged : Disk segment 3 Nat := { disk with pending := some 6 }

example : (before.append 2 7).isNone := by decide
example : (before.append 1 7).map Prod.snd = some ⟨segment, 7, 7⟩ := by decide
example : disk.stage 1 frame = some staged := by decide
example : disk.stage 2 frame = none := by decide
example : disk.stage 1 { frame with segment := earlier } = none := by decide
example : disk.stage 1 { frame with index := 7 } = none := by decide
example : staged.stage 1 frame = none := by decide
example : staged.flush.stage 1 frame = none := by decide
example : staged.recover = disk := by decide
example : (before.hear staged.ack).committed = 6 := by decide
example : (before.hear staged.flush.recover.ack).committed = 7 := by decide

end HistoryTests.Active
