import QuorumKit.SegmentedLog.Directory

/-!
# When can the writer commit Bob's fee?

All three disks hold Alice's fee. Bob's frame is in flight to each.
Only C can report a length. Try a restart at C, then a delayed ACK.
A request line gives the rule and the complete delivery schedule.
-/

open QuorumKit.SegmentedLog

private def segment : Segment := ⟨17, 2, 9, 24, 1, [1, 2, 3]⟩
private def frame : Frame Nat := ⟨segment, 1, 42⟩

private structure RunState where
  first : Disk segment 1 Nat := { saved := [41] }
  second : Disk segment 2 Nat := { saved := [41] }
  third : Disk segment 3 Nat := { saved := [41] }
  writer : Writer segment Nat := { issued := [41, 42], counts := fun _ => 1 }
  entry : Entry Nat := .active
  reports : List (Report Nat) := []

private def step (early : Bool) (run : RunState) (event : String) : Option RunState := do
  match event with
  | "A" => return { run with first := (← run.first.stage 1 frame).flush }
  | "B" => return { run with second := (← run.second.stage 1 frame).flush }
  | "C" => return { run with third := (run.third.stage 1 frame).getD run.third }
  | "flush" => return { run with third := run.third.flush }
  | "crash" => return { run with third := run.third.recover }
  | "a" => return { run with writer := run.writer.hear run.first.ack }
  | "b" => return { run with writer := run.writer.hear run.second.ack }
  | "c" => return { run with writer := run.writer.hear run.third.ack }
  | "old" => return { run with writer := run.writer.hear ⟨segment, 3, 1⟩ }
  | "stop" => return { run with entry := run.entry.apply segment segment .stop }
  | "report" =>
    -- Report too soon and C can still save and acknowledge record 42 after
    -- reporting a length that leaves it out.
    if early then
      return { run with reports := [⟨segment, 3, run.third.saved⟩] }

    let (disk, reply) ← run.third.freeze segment
    return { run with third := disk, reports := [reply] }
  | "seal" => return { run with entry := run.entry.apply segment segment (.publish run.reports) }
  | "roll" => return { run with entry := run.entry.apply segment segment (.roll 2 [2, 3, 4]) }
  | _ => none

-- Record the bytes as well as the lengths. Zero means no report or seal.
private def image (records : List Nat) : String :=
  String.intercalate "," (records.map toString)

private def view (twoCopies : Bool) (run : RunState) : String :=
  let count := run.writer.counts
  -- With the weaker rule, the writer can promise a record C has never seen.
  let promised := if twoCopies then min (count 1) (count 2) else run.writer.committed
  let disks := s!"{image run.first.saved} {image run.second.saved} {image run.third.saved}"
  -- Only frame 42 can wait in C's queue in this search.
  let queue := s!"{run.third.pending.head?.getD 0} {run.third.fenced.toNat}"
  let heard := s!"{count 1} {count 2} {count 3} {promised}"
  let report := (run.reports.head?.map fun report => image report.records).getD "0"

  let directory := match run.entry with
    | .active => "active"
    | .closing => "closing"
    | .sealed data none => s!"sealed:{image data}"
    | .sealed data (some next) => s!"rolled:{image data}:{next.start}"
  s!"{disks} {queue} {heard} {report} {directory}"

def main : IO Unit := do
  let stream ← IO.getStdin
  repeat
    let line ← stream.getLine
    if line.isEmpty then break

    let rule :: events := line.trimAscii.toString.splitOn " " | throw (IO.userError "no rule")
    unless ["all", "two", "early"].contains rule do throw (IO.userError "unknown rule")
    let some run := events.foldlM (step (rule == "early")) {}
      | throw (IO.userError s!"invalid input: {line}")
    IO.println (view (rule == "two") run)
