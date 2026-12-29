import QuorumKit.SegmentedLog.Inventory
import QuorumKit.SWIM.Exchange

/-!
# Does the delete follow the old disk's address?

Disk 10 leaves. Disk 11 takes its address. Deliver the old arrival,
inventory and delete to the new occupant. The directory still needs
both records on disk 11. Replay the messages in any order after the address change.
-/

open QuorumKit.SegmentedLog

private def segment : Segment := ⟨17, 2, 9, 24, 10, [10, 20, 30]⟩
private def original : Inventory Nat := ⟨segment, 0, 10, [41, 42]⟩
private def shortCopy : Inventory Nat := ⟨segment, 0, 20, [41]⟩
private def longCopy : Inventory Nat := ⟨segment, 0, 30, [41, 42, 43]⟩

private def arrival : QuorumKit.SWIM.Report := ⟨10, 3, .alive⟩
private def latest := [{ arrival with state := .left }, (QuorumKit.SWIM.Owner.join 11).report]

private structure Copies where
  directory : Archive segment Nat
  disks : List (Inventory Nat)
  deletion : Inventory Nat
  view : QuorumKit.SWIM.Gossip := { copies := 1 }
  acceptedOld : Bool := false

-- Ask each remaining disk to answer for the new directory revision.
private def collect (revision : Nat) (disks : List (Inventory Nat)) : List (Inventory Nat) :=
  disks.map fun disk => { disk with revision := revision }

private def move : Option Copies := do
  let entry := (Entry.closing : Entry Nat).apply segment segment
    (.publish [⟨segment, 10, original.saved⟩, ⟨segment, 30, longCopy.saved⟩])
  let archive ← entry.archive segment

  let repaired ← archive.repair 20 shortCopy original
  let trimmed ← archive.trim 30 longCopy
  let spare := Inventory.mk segment 0 11 (← archive.fetch original)
  let disks := [spare, { shortCopy with saved := repaired }, { longCopy with saved := trimmed }]

  let expanded ← archive.publish 11 spare
  let directory ← expanded.retire 10 (collect expanded.revision disks)
  let deletion := { original with revision := directory.revision }
  let view := QuorumKit.SWIM.Gossip.receive { copies := 1 } latest
  return { directory, disks := collect directory.revision disks, deletion, view }

private def deliver (byAddress : Bool) (copies : Copies) (event : String) : Option Copies := do
  let archive := copies.directory
  match event with
  | "restart" =>
    let old := QuorumKit.SWIM.Gossip.receive { copies := 1 } [arrival]
    return { copies with view := old }
  | "exchange" => return { copies with view := copies.view.receive latest }
  | "arrival" => return { copies with view := copies.view.record arrival }
  | "inventory" => return { copies with acceptedOld := archive.inspect 11 (some original) != .unknown }
  | "delete" =>
    -- The message names disk 10. Only the recipient knows this address now
    -- belongs to 11. Compare its own ID before erasing anything.
    let target := if byAddress then copies.deletion.copy else 11
    if archive.canErase target copies.deletion copies.disks then
      return { copies with disks := copies.disks.filter (·.copy != 11) }
    return copies
  | _ => none

private def summary (copies : Copies) : String :=
  let old := copies.view.snapshot.contains arrival
  let disks := copies.disks.map fun report => s!"{report.copy}:{report.saved}"
  s!"old arrival: {old}, old inventory: {copies.acceptedOld}, copies: {String.intercalate ", " disks}"

private def run (byAddress : Bool) (events : List String) : IO Unit := do
  let some copies := move | throw (IO.userError "incomplete move")
  let some result := events.foldlM (deliver byAddress) copies | throw (IO.userError "bad event")
  IO.println (summary result)

def main (args : List String) : IO Unit := do
  if args == ["--replay"] then
    let stream ← IO.getStdin
    repeat
      let line ← stream.getLine
      if line.isEmpty then break

      let mode :: events := line.trimAscii.toString.splitOn " " | throw (IO.userError "no mode")
      unless mode == "id" || mode == "address" do throw (IO.userError "unknown mode")
      run (mode == "address") events
  else
    for byAddress in [false, true] do
      run byAddress ["restart", "arrival", "exchange", "inventory", "delete"]
