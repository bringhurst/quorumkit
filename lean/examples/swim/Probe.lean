import QuorumKit.SWIM

/-!
# Can B reach the printer?

The front desk A gets no answer from printer C. Give each hop through
the back desk B one millisecond.
When can A hear back? Try losing B's last message as well.
Run `lake env lean --run lean/examples/swim/Probe.lean`.
-/

open QuorumKit.SWIM

private def a : Peer := { localId := 0, boot := 1 }
private def b : Peer := { localId := 1, boot := 1 }
private def c : Peer := { localId := 2, boot := 1 }

private def deliver (now : Nat) (step : Step) (to : Peer) : Option Step := do
  let [packet] := step.send | none
  guard (packet.to == to.localId)
  return to.receive now step.next.localId packet.message

private def printer : Option (Observation × Observation × Observation) := do
  let start ← a.probe 0 c.localId [b.localId] 3 10
  let direct ← start.next.timer
  let ask := start.next.timeout 3 direct

  let ping ← deliver 4 ask b
  let ack ← deliver 5 ping c
  let relay ← deliver 6 ack ping.next
  let answer ← deliver 7 relay ask.next

  -- Start from A's wait for B again. This time the last packet gets lost.
  let last ← ask.next.timer
  let silence := ask.next.timeout 10 last

  -- Pause A before it asks B. Run the first timer after A wakes up.
  let paused := start.next.timeout 90 direct
  guard paused.send.isEmpty

  return (← answer.result, ← silence.result, ← paused.result)

def main : IO Unit := do
  let some (answer, silence, paused) := printer | throw (IO.userError "Missing probe result")
  unless answer.outcome == .answered (some b.localId) && silence.outcome == .missed &&
      paused.outcome == .missed do
    throw (IO.userError "Unexpected route")

  IO.println s!"{answer.observedAt} ms: A heard from C through B"
  IO.println s!"{silence.observedAt} ms: A missed C after losing B's reply"

  let delay := paused.observedAt - paused.deadline
  IO.println s!"{paused.observedAt} ms: A ran the timer {delay} ms past the deadline"
