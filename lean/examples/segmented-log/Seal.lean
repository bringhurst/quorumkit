import QuorumKit.HistoryChecks.ReplicatedLog
import QuorumKit.SegmentedLog.Directory

/-!
# Can the writer give Bob the seventh receipt?

The north office and the front desk have saved seven records. Only
ferry disk C answers the seal request. Change the order of one flush
and a restart. Can a reader still get seven records at the north office?
-/

open QuorumKit.SegmentedLog

private def segment : Segment := ⟨17, 2, 9, 24, 1, [1, 2, 3]⟩

private def roll (disk : Disk segment 3 Nat) : IO Unit := do
  let first : Disk segment 1 Nat := { saved := List.range 7 }
  let second : Disk segment 2 Nat := { saved := List.range 7 }
  let writer : Writer segment Nat := { issued := first.saved }
  let heard := ((writer.hear first.ack).hear second.ack).hear disk.ack
  IO.println s!"saved {first.ack.count} {second.ack.count} {disk.ack.count}, promised {heard.committed}"

  let intent := (Entry.active : Entry Nat).apply segment segment .stop
  let some (fenced, report) := disk.freeze segment | throw (IO.userError "wrong disk")
  let saved := intent.apply segment segment (.publish [report])

  -- The new coordinator gets just the directory entry from the voter.
  let .sealed records (some next) := saved.apply segment segment (.roll 2 [2, 3, 4])
    | throw (IO.userError "waiting for the seal")

  -- The north office still has all seven records. The seal determines
  -- which ones belong here and where the next writer starts.
  unless saved.readSeal first.saved == some records && next.start == segment.start + records.length do
    throw (IO.userError "read crossed the seal")

  let active := writer.issued.take heard.committed
  let conflict := QuorumKit.HistoryChecks.ReplicatedLog.check [⟨1, active⟩, ⟨3, records⟩]
  if conflict.isSome then throw (IO.userError "readers disagree")

  let late := fenced.recover.stage 1 ⟨segment, records.length, 7⟩
  IO.println s!"sealed {records.length}, next offset {next.start}, late append {late.isSome}"

def main : IO Unit := do
  let last : Disk segment 3 Nat := { saved := List.range 6 }
  let some pending := last.stage 1 ⟨segment, 6, 6⟩ | throw (IO.userError "gap")

  -- A crash loses the queue. Without the crash, freeze drains it. Only the
  -- last run lets C acknowledge the seventh record before the seal begins.
  roll pending.recover
  roll pending
  roll pending.flush.recover
