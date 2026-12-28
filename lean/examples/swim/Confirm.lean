import QuorumKit.SWIM.Lifeguard.Suspicion

/-!
# Did two desks miss C?

A misses C at 10 ms. B repeats A's report. Expect A's alarm to stay
at 50 ms. Now let B miss C too and see how much time C has left.
Run `lake env lean --run lean/examples/swim/Confirm.lean`.
-/

open QuorumKit.SWIM QuorumKit.SWIM.Lifeguard

private def check : Option (List Nat) := do
  let settings : Settings := { wait := 3, period := 10, grace := 20, copies := 3, room := 2 }
  let peers := [2, 3, 4].map fun node => (Owner.join node).report
  let a ← Detector.start settings 1 1 0 peers

  let start ← Suspicion.step {} a 0 (.probe 3 [])
  let missed ← start.book.step start.next 10 (.timeout (← start.next.peer.timer))
  let [first] := missed.next.alarms | none

  let rumor : Report := ⟨3, 0, .suspect⟩
  let tell (prior : Suspicion.Effects) (now sender source : Nat) :=
    let ping : Packet := ⟨1, .ping ⟨sender, 1, now, 1⟩⟩
    prior.book.step prior.next now (.receive sender ⟨ping, [rumor]⟩) [⟨rumor, source⟩]

  let repeated ← tell missed 12 2 1
  let [same] := repeated.next.alarms | none

  let second ← tell repeated 14 2 2
  let [earlier] := second.next.alarms | none

  let third ← tell second 32 4 4
  let [fired] := third.fired | none
  guard ((← third.next.view 3).report.state = .dead)

  return [first.due, same.due, earlier.due, fired.due]

def main : IO Unit := do
  let some [50, 50, 38, 30] := check | throw (IO.userError "Unexpected alarm")

  IO.println "A misses C at 10 ms. Alarm at 50 ms"
  IO.println "B repeats A's report. Alarm at 50 ms"
  IO.println "B misses C too. Alarm at 38 ms"
  IO.println "D's report arrives at 32 ms. The alarm was due at 30 ms. Fire now"
