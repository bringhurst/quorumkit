import QuorumKit.SWIM

/-!
# Can A read just the first report?

C tells A that B left and that C is alive. Drop the last byte of
C's ACK. Check B's row and A's timer before trying the full reply.
Run `lake env lean --run lean/examples/swim/Wire.lean`.
-/

open QuorumKit.SWIM

private def settings : Settings := { wait := 3, period := 10, grace := 20, copies := 2, room := 2 }

private def reply : Option (Detector × ByteArray) := do
  let b := Owner.join 2
  let a ← Detector.start settings 1 7 0 [b.report, (Owner.join 3).report]
  let c ← Detector.start settings 3 5 0 [(Owner.join 1).report, b.report]

  -- C hears about B's departure. A hears a suspicion about C.
  let printer ← c.step 0 (.notice b.leave.report)
  let heard ← a.step 0 (.notice ⟨3, 0, .suspect⟩)
  let waiting ← heard.next.step 0 (.probe 3 [])
  let [ping] := waiting.send | none

  let answer ← printer.next.receive 1 1 (← Wire.encode 1 ping)
  let [ack] := answer.send | none
  guard (ack.reports == [b.leave.report, ⟨3, 1, .alive⟩])
  return (waiting.next, ← Wire.encode 3 ack)

def main : IO Unit := do
  let some (a, bytes) := reply | throw (IO.userError "Missing ACK")
  let short := bytes.extract 0 (bytes.size - 1)

  unless (a.receive 2 3 short).isNone && a.peer.timer.isSome &&
      (a.view 2).map (·.report.state) == some .alive do
    throw (IO.userError "Accepted a short reply")
  IO.println s!"{short.size} bytes: A keeps waiting and still sees B alive"

  let some done := a.receive 2 3 bytes | throw (IO.userError "Lost the full reply")
  unless done.next.peer.timer.isNone && (done.result.map (·.outcome)) == some (.answered none) &&
      done.changed.map View.report == [⟨2, 0, .left⟩, ⟨3, 1, .alive⟩] do
    throw (IO.userError "Unexpected reply")
  IO.println s!"{bytes.size} bytes: A stops the timer, learns B left and sees C alive at 1"
