import QuorumKit.SegmentedLog.History.Retention

/-!
# Who has the last open file?

The archive is sending a replacement copy while Bob reads the correction.
Commit the new log start. Try to delete the file between closes, after
restarting the process and after replacing the disk at the same address.
-/

namespace HistoryTests.Retention
open QuorumKit.SegmentedLog QuorumKit.SegmentedLog.Retention

private def source : Segment := ⟨7, 0, 1, 0, 1, [1, 2, 3]⟩
private def next := source.successor 2 2 [2, 3, 4]
private def archive : Archive source UInt8 := { records := [41, 42] }
private def file : File UInt8 := ⟨⟨source, 0, 3, [41, 42]⟩, 9, 0, []⟩
private def target : Target := ⟨source, 3, 0⟩

private def race : Option Bool := do
  let (reading, bob) ← file.pin source archive .consumer
  let (both, repair) ← reading.pin source archive .repair
  guard (!(both.canErase target next archive []))
  let copying := both.release bob
  guard (!(copying.canErase target next archive []))
  guard ((copying.pin next archive .consumer).isNone)
  let idle := copying.release repair
  guard (idle.canErase target next archive [])

  -- A second close for Bob's old pin must leave a later read alone.
  let (another, _) ← idle.pin source archive .consumer
  guard (!((another.release bob).canErase target next archive []))
  -- The old process exits with a repair still open. Reuse the disk
  -- and Bob's serial number. His delayed close belongs to process 9.
  let reopened := both.restart
  let (active, current) ← reopened.pin source archive .consumer
  guard (current.serial = bob.serial ∧ current.incarnation = 10)
  guard (active.release bob = active)
  return !((active.release bob).canErase target next archive [])

#guard race == some true
#guard !(file.canErase target source archive [])
#guard !(file.canErase target { next with start := 1 } archive [])
#guard !(file.canErase target { next with lineage := 8 } archive [])
#guard !(({ file with image.copy := 4 } : File UInt8).canErase target next archive [])
#guard !(file.canErase { target with segment.generation := 2 } next archive [])
#guard !(file.canErase target next ({ archive with revision := 1 } : Archive source UInt8) [])

-- Two empty segments can have the same start. Only the segment number
-- shows which one the metadata service expired.
private def empty : Archive source UInt8 := { records := [] }
#guard !(file.canErase target source empty [])
#guard file.canErase target (source.successor 0 2 [2, 3, 4]) empty []

-- A live segment can lose a retired copy only with evidence from each
-- remaining replica at the new revision. Lose one report and try again.
private def moved : Archive source UInt8 := { archive with copies := [1, 2, 4], retired := [3], revision := 2 }
private def reports := moved.copies.map fun peer => Inventory.mk source 2 peer moved.records
private def old := { file with image.revision := 2 }
private def retire := { target with revision := 2 }

#guard !(old.canErase retire source moved reports.tail)
#guard !(old.canErase target source moved reports)
#guard old.canErase retire source moved reports

-- The directory and the target agree. A log start from a different
-- assignment still cannot authorize a pin or deletion on this disk.
#guard (file.pin { source with generation := 2 } archive .consumer).isNone
#guard (file.pin { source with writer := 2 } archive .repair).isNone
#guard !(file.canErase target { next with generation := 2 } archive [])
#guard !(file.canErase target { next with copies := [2, 2, 4] } archive [])
#guard !(old.canErase retire { source with writer := 2 } moved reports)

end HistoryTests.Retention
