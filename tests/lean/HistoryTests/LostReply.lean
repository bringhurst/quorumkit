import QuorumKit.SegmentedLog.History.Read
import QuorumKit.SegmentedLog.Requests

/-!
# Did the retry put 42 in the next segment?

Lose the producer reply and the coordinator's first seal report. Recover
from the committed intent and the fence on disk. Then read both segments
through the same log offset that the producer got back on retry.
-/

namespace HistoryTests.LostReply
open QuorumKit.SegmentedLog

private def first : Segment := ⟨7, 0, 1, 0, 1, [1, 2, 3]⟩
private def second := first.successor 2 2 [2, 3, 4]

-- Each call returns a disk that can send a cumulative ACK for both bytes.
private def save (peer : Nat) : Option (Disk first peer UInt8) := do
  let disk : Disk first peer UInt8 := {}
  let one ← disk.stage 1 ⟨first, 0, 41⟩
  let two ← one.flush.stage 1 ⟨first, 1, 42⟩
  return two.flush

private def restart : Option (List (Page UInt8)) := do
  let a ← save 1
  let b ← save 2
  let c ← save 3
  let writer : Writer first UInt8 := { issued := [41, 42] }
  let committed := ((writer.hear a.ack).hear b.ack).hear c.ack
  guard (committed.committed = 2)

  -- Save the request number and its result. Lose the reply before delivery.
  let result ← record [] ⟨42, (42 : UInt8), first.address 1⟩
  let intent := (Entry.active : Entry UInt8).apply first first .stop
  let (fenced, _) ← c.freeze first

  -- The new coordinator sees the intent. Ask the restarted replica again.
  let (closed, report) ← fenced.recover.freeze first
  let published := intent.apply first first (.publish [report])
  let rolled := published.apply first first (.roll 2 [2, 3, 4])
  guard ((closed.stage 1 ⟨first, 2, 99⟩).isNone)
  guard (retry result (some 42) 42 = .receipt (first.address 1))
  guard (retry result (some 42) 99 = .conflict)

  let prior ← Page.sealed first rolled closed.saved
  guard (prior.next = some second)

  -- An ACK for the old segment cannot commit the new writer's first byte.
  let leader : Writer second UInt8 := { issued := [43] }
  let late := leader.hear b.ack
  guard (late.committed = 0)
  let saved : Disk second 2 UInt8 := { saved := [43] }
  let heard := ((late.hear saved.ack).hear ⟨second, 3, 1⟩).hear ⟨second, 4, 1⟩
  let current ← Page.fresh second .active heard saved
  return [prior, current]

example : restart.map (fun pages => read first pages 1 2) = some (.records [42, 43]) := by decide
example : restart.map (fun pages => read first pages.tail 1 2) = some .retry := by decide

-- Retention commits the new start before the old copy can be deleted.
example : restart.map (fun pages => read second pages.tail 1 2) = some (.expired 2) := by decide
example : restart.map (fun pages => read second pages.tail 2 1) = some (.records [43]) := by decide

-- The local tail includes a third record. A follower heard about one
-- committed record. The barrier establishes that the writer reached two.
private def localCopy : Disk first 2 UInt8 := { saved := [41, 42, 99] }
private def barrier : Writer first UInt8 := { issued := [41, 42, 99], counts := fun _ => 2 }

example : (Page.follower first .active 1 localCopy).map Page.records = some [41] := by decide
example : Page.follower second .active 1 localCopy = none := by decide
example : Page.follower first .closing 1 localCopy = none := by decide
example : (Page.fresh first .active barrier localCopy).map Page.records = some [41, 42] := by decide
example : Page.sealed first (.sealed [41, 42] none) [41, (99 : UInt8)] = none := by decide

-- Two consecutive rolls can leave the middle segment empty. Keep its
-- link so a skipped segment and a correct empty one have different traces.
private def third := second.successor 0 3 [2, 3, 4]
private def a : Page Nat := ⟨first, [41, 42], some second⟩
private def b : Page Nat := ⟨second, [], some third⟩
private def c : Page Nat := ⟨third, [43], none⟩

example : read first [a, b, c] 1 4 = .records [42, 43] := by decide
example : read first [a, b, c] 3 1 = .records [] := by decide
example : read first [a, b, c] 4 1 = .retry := by decide
example : read first [a, c] 1 2 = .retry := by decide
example : read first [a, b, b, c] 1 2 = .retry := by decide
example : read first [a, { b with records := [99] }, c] 1 2 = .retry := by decide
example : read first [a, { b with next := none }, c] 1 2 = .retry := by decide
example : read first [a, b, { c with segment := { third with lineage := 8 } }] 1 2 = .retry := by decide

end HistoryTests.LostReply
