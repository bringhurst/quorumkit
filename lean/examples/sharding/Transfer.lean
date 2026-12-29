import QuorumKit.Sharding.Transfer
import QuorumKit.AtomicCommit.TwoPhase

/-!
# Can the group at 4 grant both requests?

Split [12,4) or merge its two eastern neighbors. Both transactions
need the group at 4. Crash after any save. Rebuild the proposed map
from the reservation and collect the votes again from disk.
-/

open QuorumKit.Sharding QuorumKit.AtomicCommit

private def parent : Row 16 := ⟨⟨12, 4⟩, 7, 1⟩
private def first : Row 16 := ⟨⟨4, 6⟩, 8, 1⟩
private def second : Row 16 := ⟨⟨6, 8⟩, 9, 1⟩
private def rows : List (Row 16) := [parent, first, second, ⟨⟨8, 12⟩, 10, 1⟩]

private def divide : Edit 16 := ⟨41, 0, [parent], [⟨⟨12, 0⟩, 11, 2⟩, ⟨⟨0, 4⟩, 12, 2⟩]⟩
private def combine : Edit 16 := ⟨42, 0, [first, second], [⟨⟨4, 8⟩, 13, 2⟩]⟩

private structure Disk where
  book : Directory 16
  votes : List (Nat × Participant) := []
  decision : Option Outcome := none

private def begin : Option Disk := do
  let table ← RangeMap.check rows
  return { book := { table } }

private def replies (disk : Disk) (transaction : Transaction) : List Reply :=
  disk.votes.filterMap fun (group, voter) =>
    voter.vote.map fun vote => ⟨transaction, group, vote⟩

private def step (disk : Disk) (event : String) : Option Disk := do
  let book := disk.book

  -- The coordinator loses its memory. The reservations, votes and decision survive.
  if event == "restart" then
    let table ← RangeMap.check book.table.rows
    return ⟨⟨table, book.version, book.tasks⟩, disk.votes, disk.decision⟩

  if event == "split" || event == "merge" then
    let request := if event == "split" then divide else combine
    return { disk with book := (book.reserve request).getD book }

  let task ← book.tasks.head?
  let operation := task.edit.operation
  let transaction : Transaction := ⟨operation, task.groups⟩

  if event == "prepare" then
    let group ← task.groups[disk.votes.length]?
    let prepared := Participant.prepare {} transaction transaction group .prepared
    return { disk with votes := (group, prepared) :: disk.votes }

  if event == "decide" then
    let decision := transaction.decide disk.decision (replies disk transaction)
    return { disk with decision }

  -- Publication changes the map. The new writers still have to wait for activation.
  let command ← match event with
    | "freeze" => some Command.freeze
    | "seal" => some (.seal [41, 42])
    | "copy" => some (.verify [41, 42])
    | "publish" => some (.publish ⟨operation, task.groups, disk.decision == some .commit⟩)
    | "activate" => some .activate
    | "abort" => some .abort
    | _ => none

  return { disk with book := (book.apply operation command).getD book }

private def showRow (gate : Gate 16) : String :=
  let row := gate.row
  let name := s!"{row.arc.start.val}:{row.arc.stop.val}:{row.group}:{row.generation}"
  if gate.retired then name ++ "-" else name ++ "+"

private def view (disk : Disk) (early : Bool) : String :=
  let book := disk.book
  let current := book.gates (fun _ => 1)
  let operation := (book.tasks.head?.map (·.edit.operation)).getD 0
  let granted := disk.decision == some .commit
  let header := s!"{book.version} {operation} {book.tasks.length} {disk.votes.length} {granted}"

  -- A broken host treats the reservation as permission to serve.
  let extra := if early && operation == 41 then
      divide.targets.map (fun row => Gate.mk row 1 false [])
    else []
  header ++ " " ++ String.intercalate " " ((current ++ extra).map showRow)

private def play (events : List String) (early := false) : IO String := do
  let some start := begin | throw (IO.userError "initial map")
  let some disk := events.foldlM step start | throw (IO.userError "bad schedule")
  return view disk early

def main (args : List String) : IO Unit := do
  if args == ["--replay"] then
    let input ← IO.getStdin
    repeat
      let line ← input.getLine
      if line.isEmpty then break
      let rule :: events := line.trimAscii.toString.splitOn " " | throw (IO.userError "rule")
      unless ["current", "early"].contains rule do throw (IO.userError "unknown rule")
      IO.println (← play events (rule == "early"))
    return

  let stopped := ["split", "merge", "freeze", "seal", "restart", "abort", "copy"]
  let saved := stopped ++ List.replicate 5 "prepare" ++ ["decide", "publish"]
  IO.println (← play stopped)
  IO.println (← play saved)
  IO.println (← play (saved ++ ["activate"]))
