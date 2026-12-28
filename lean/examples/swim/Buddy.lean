import QuorumKit.SWIM.Lifeguard.Buddy

/-!
# How soon can C answer B's suspicion?

B has already sent its only copy. A asks B to ping C. Expect C to
hear the suspicion on that ping and answer on the same round trip.
Run `lake env lean --run lean/examples/swim/Buddy.lean`.
-/

open QuorumKit.SWIM QuorumKit.SWIM.Lifeguard

private def desk (node : Node) :=
  let settings : Settings := { wait := 3, period := 10, grace := 20, copies := 1, room := 1 }
  let others := ([1, 2, 3, 4].erase node).map fun n => (Owner.join n).report
  Detector.start settings node 1 0 others

private def check : Option (Nat × Nat × Nat) := do
  let rumor : Report := ⟨3, 0, .suspect⟩
  let b ← Buddy.step (← desk 2) 0 (.notice rumor)

  -- Spend B's join and the suspicion on replies to D.
  let ping (seq : Nat) := Event.receive 4 ⟨⟨2, .ping ⟨4, 1, seq, 2⟩⟩, []⟩

  let first ← Buddy.step b.next 1 (ping 1)
  let last ← Buddy.step first.next 2 (ping 2)
  guard (last.send.map Datagram.reports == [[rumor]])

  let request := Event.receive 1 ⟨⟨2, .request ⟨1, 1, 1, 3⟩⟩, []⟩
  let [plain] := (← last.next.step 4 request).send | none
  let helper ← Buddy.step last.next 4 request
  let [warning] := helper.send | none
  guard (warning.reports == [rumor])

  let c ← Buddy.step (← desk 3) 5 (.receive 2 warning)
  let [reply] := c.send | none
  let back ← Buddy.step helper.next 6 (.receive 3 reply)
  guard back.next.alarms.isEmpty

  return (plain.reports.length, c.next.owner.incarnation, (← back.next.view 3).report.incarnation)

def main : IO Unit := do
  let some (0, 1, 1) := check | throw (IO.userError "Missing refutation")

  IO.println "2 ms: B sends its last copy to D"
  IO.println "4 ms: B warns C on the ping it sends for A"
  IO.println "5 ms: C replies at incarnation 1"
  IO.println "6 ms: B cancels its alarm"
