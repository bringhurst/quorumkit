import QuorumKit.SWIM

/-!
# Can the printer stop A's suspicion timer?

The front desk misses the upstairs printer at 10 ms. Try delivering
the printer's answer at 14 ms, then at 31 ms. The alarm is due at 30.
Can the same answer help in both cases? Run
`lake env lean --run lean/examples/swim/Reports.lean`.
-/

open QuorumKit.SWIM

private def printer : Option (View × View × View) := do
  let a : Peer := { localId := 1, boot := 1 }
  let c := Owner.join 3
  let known ← View.watch a.localId 0 20 c.report

  let start ← a.probe 0 c.node [2] 3 10
  let ask := start.next.timeout 3 (← start.next.timer)
  let miss ← (ask.next.timeout 10 (← ask.next.timer)).result

  -- Both runs start with the same miss and the same alarm for incarnation 0.
  let waiting := known.observe known.report.incarnation miss
  let alarm ← waiting.alarm

  -- Only the printer can raise its incarnation. The old alarm can still
  -- reach the desk after the reply, so check what happens when it fires.
  let reply := (c.refute waiting.report).report
  let heard := waiting.merge 14 reply
  guard (heard.expire 30 alarm == heard)

  -- This time let the alarm win. The desk can still correct its report.
  let lost := waiting.expire 30 alarm
  guard ((lost.merge 31 reply).report == heard.report)
  return (waiting, heard, lost)

def main : IO Unit := do
  let some (waiting, heard, lost) := printer | throw (IO.userError "Missing suspicion")
  unless waiting.report.state == .suspect && heard.report.state == .alive &&
      lost.report.state == .dead do
    throw (IO.userError "Unexpected report about C")

  IO.println s!"{waiting.observedAt} ms: A suspects C at incarnation {waiting.report.incarnation}"
  IO.println s!"{heard.observedAt} ms: A hears from C at incarnation {heard.report.incarnation}"
  IO.println s!"{lost.observedAt} ms: Without that answer, A marks C dead"
