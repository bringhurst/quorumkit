import QuorumKit.SegmentedLog.Directory

/-!
# Which delivery makes a second receipt safe?

All three disks hold Ada's sale. Bo's frame is in flight to each.
Only C can report a length. Try a restart at C, then a delayed ACK.
A request line gives the rule and the complete delivery schedule.
-/

open QuorumKit.SegmentedLog

private def segment : Segment := ⟨17, 2, 9, 24, 1, [1, 2, 3]⟩
private def frame : Frame Nat := ⟨segment, 1, 42⟩

private structure Shop where
  first : Disk segment 1 Nat := { saved := [41] }
  second : Disk segment 2 Nat := { saved := [41] }
  third : Disk segment 3 Nat := { saved := [41] }
  writer : Writer segment Nat := { issued := [41, 42], counts := fun _ => 1 }
  entry : Entry Nat := .active
  reports : List (Report Nat) := []

private def step (early : Bool) (shop : Shop) (event : String) : Option Shop := do
  match event with
  | "A" => return { shop with first := (← shop.first.stage 1 frame).flush }
  | "B" => return { shop with second := (← shop.second.stage 1 frame).flush }
  | "C" => return { shop with third := (shop.third.stage 1 frame).getD shop.third }
  | "flush" => return { shop with third := shop.third.flush }
  | "crash" => return { shop with third := shop.third.recover }
  | "a" => return { shop with writer := shop.writer.hear shop.first.ack }
  | "b" => return { shop with writer := shop.writer.hear shop.second.ack }
  | "c" => return { shop with writer := shop.writer.hear shop.third.ack }
  | "old" => return { shop with writer := shop.writer.hear ⟨segment, 3, 1⟩ }
  | "stop" => return { shop with entry := shop.entry.apply segment segment .stop }
  | "report" =>
    if early then
      return { shop with reports := [⟨segment, 3, shop.third.saved⟩] }

    let (disk, reply) ← shop.third.freeze segment
    return { shop with third := disk, reports := [reply] }
  | "seal" => return { shop with entry := shop.entry.apply segment segment (.publish shop.reports) }
  | "roll" => return { shop with entry := shop.entry.apply segment segment (.roll 2 [2, 3, 4]) }
  | _ => none

-- Record the bytes as well as the lengths. Zero means no report or seal.
private def image (records : List Nat) : String :=
  String.intercalate "," (records.map toString)

private def view (twoCopies : Bool) (shop : Shop) : String :=
  let count := shop.writer.counts
  let promised := if twoCopies then min (count 1) (count 2) else shop.writer.committed
  let disks := s!"{image shop.first.saved} {image shop.second.saved} {image shop.third.saved}"
  let queue := s!"{shop.third.pending.getD 0} {shop.third.fenced.toNat}"
  let heard := s!"{count 1} {count 2} {count 3} {promised}"
  let report := (shop.reports.head?.map fun report => image report.records).getD "0"

  let directory := match shop.entry with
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
    let some shop := events.foldlM (step (rule == "early")) {}
      | throw (IO.userError s!"invalid input: {line}")
    IO.println (view (rule == "two") shop)
