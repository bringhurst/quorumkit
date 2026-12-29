import QuorumKit.SWIM.Lifeguard.Probe

/-!
# Was A listening when B called back?

A misses the printer C. Helper B tried C too. If A misses B's call,
expect A to give the next probe another 10 ms.
Run `lake env lean --run lean/examples/swim/Pace.lean`.
-/

open QuorumKit.SWIM QuorumKit.SWIM.Lifeguard

private def settings : Settings := { wait := 3, period := 10, grace := 20, copies := 3, room := 2 }

private def check (deliver : Bool) : Option (Nat × Nat × Nat) := do
  let a ← Detector.start settings 1 1 0 [(Owner.join 2).report, (Owner.join 3).report]
  let b ← Detector.start settings 2 1 0 [(Owner.join 1).report, (Owner.join 3).report]

  -- Drop both pings to C. B can still tell A it tried.
  let (pace, first) ← Pace.step {} a 0 (.probe 3 [2])
  let (pace, ask) ← pace.step first.next 3 (.timeout (← first.next.peer.timer))
  let [request] := ask.send | none
  let (helper, _) ← Pace.step {} b 4 (.receive 1 request)
  let (_, [id]) := helper.tick 7 | none

  let pace := if deliver then pace.nack ask.next 8 2 id else pace
  let (pace, miss) ← pace.step ask.next 10 (.timeout (← ask.next.peer.timer))
  guard ((← miss.result).outcome = .missed)

  let (_, second) ← pace.step miss.next 10 (.probe 3 [2])
  let attempt ← second.next.peer.pending
  return (pace.score.val, attempt.askAt, attempt.deadline)

def main : IO Unit := do
  for deliver in [true, false] do
    let some (score, ask, deadline) := check deliver | throw (IO.userError "Missing probe")
    let expected := if deliver then (1, 16, 30) else (2, 19, 40)
    unless (score, ask, deadline) == expected do throw (IO.userError "Unexpected timer")

    let reply := if deliver then "heard" else "missed"
    IO.println s!"A {reply} B. Score {score}, ask at {ask} ms, deadline {deadline} ms"
