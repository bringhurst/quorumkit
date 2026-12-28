import QuorumKit.SWIM

/-!
# What can a late ACK change?

A misses C twice. The reply to probe 2 arrives during probe 3.
Expect a third miss. Check C's row when A runs the old alarm.
Run `lake env lean --run lean/examples/swim/Detector.lean`.
-/

open QuorumKit.SWIM QuorumKit.SWIM.Detector

private def settings : Settings := { wait := 3, period := 10, grace := 20, copies := 2, room := 2 }

private def fire (d : Detector) : Option Result := do
  let timer ← d.peer.timer
  d.step timer.due (.timeout timer)

private def miss (d : Detector) : Option Detector := do
  let direct ← fire d
  let last ← fire direct.next
  let result ← last.result
  guard (result.outcome == .missed)
  return last.next

private def printer (deliver : Bool) : Option (View × Observation × View) := do
  let a ← Detector.start settings 1 1 0 [(Owner.join 3).report]
  let c ← Detector.start settings 3 1 0 [(Owner.join 1).report]

  -- Drop the first ping. A puts its suspicion on the second ping.
  let first ← a.step 0 (.probe 3 [])
  let waiting ← miss first.next
  let row ← waiting.view 3
  let alarm ← row.alarm

  let second ← waiting.step 10 (.probe 3 [])
  let [ping] := second.send | none
  let response ← c.step 11 (.receive 1 ping)
  let [ack] := response.send | none
  let again ← miss second.next

  -- Lose the third ping. Deliver the ACK for probe 2 after A's direct timer.
  let third ← again.step 20 (.probe 3 [])
  let asking ← fire third.next
  let current ← if deliver then do
      let late ← asking.next.step 24 (.receive 3 ack)
      guard late.result.isNone
      pure late.next
    else pure asking.next

  let last ← fire current
  let result ← last.result
  guard (result.outcome == .missed && current.sampled == 0)

  let expired ← last.next.step alarm.due (.expire alarm)
  return (row, result, ← expired.next.view 3)

def main : IO Unit := do
  let some (row, result, heard) := printer true | throw (IO.userError "Missing reply")
  let some (_, lost, dead) := printer false | throw (IO.userError "Missing alarm")

  unless result == lost && result.probe.sequence == 3 && row.report == ⟨3, 0, .suspect⟩ &&
      heard.report == ⟨3, 1, .alive⟩ && dead.report == ⟨3, 0, .dead⟩ do
    throw (IO.userError "Unexpected observation")

  IO.println s!"{row.observedAt} ms: A suspects C at incarnation {row.report.incarnation}"
  IO.println s!"{heard.observedAt} ms: The late ACK brings news of incarnation {heard.report.incarnation}"
  IO.println s!"{result.observedAt} ms: A misses probe {result.probe.sequence} and still sees C alive"
  IO.println s!"{dead.observedAt} ms: If the ACK gets lost, A marks C dead"
