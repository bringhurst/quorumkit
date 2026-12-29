import QuorumKit.SWIM.History

/-!
# How many times can B confirm A's suspicion?

B misses C and tells A. D repeats B's story. Expect the same alarm
at A. Now let D miss C too. A should move the alarm up by 12 ms.
-/

namespace HistoryTests.LifeguardSuspicion
open QuorumKit.SWIM QuorumKit.SWIM.Lifeguard Suspicion

private def settings : Settings := { wait := 3, period := 10, grace := 20, copies := 3, room := 2 }
private def start := Detector.start settings 1 7 0 ([2, 3, 4].map fun n => (Owner.join n).report)
private def rumor : Report := ⟨3, 0, .suspect⟩
private def b : Claim := ⟨rumor, 2⟩
private def d : Claim := ⟨rumor, 4⟩

private def first : Option Effects := do
  Suspicion.step {} (← start) 5 (.notice rumor) [b]

private def tell (out : Effects) (now : Nat) (sender : Node) (claim : Claim) :=
  let ping : Packet := ⟨1, .ping ⟨sender, 1, now, 1⟩⟩
  out.book.step out.next now (.receive sender ⟨ping, [claim.report]⟩) [claim]

private def relay := first.bind fun out => tell out 6 4 b
private def both := relay.bind fun out => tell out 7 4 d

#guard (first.map (·.next.alarms)) = some [⟨1, 3, 0, 45⟩]
#guard (relay.map (·.next.alarms)) = some [⟨1, 3, 0, 45⟩]
#guard (both.map (·.next.alarms)) = some [⟨1, 3, 0, 33⟩]
#guard (both.map (·.changed)) = some []
#guard (both.map fun out => out.send.map Prod.snd) = some [[d]]
#guard (both.bind fun out => tell out 6 4 d).isNone

-- At 33 ms the old timer has another 12 ms to run. Only the new
-- token can fire. A later copy of B's news must leave C dead.
private def expired : Option Bool := do
  let out ← both
  let [alarm] := out.next.alarms | none
  let early ← out.book.step out.next 32 (.expire alarm)
  guard (early.next.alarms == [alarm])

  let fired ← early.book.step early.next 33 (.expire alarm)
  let old ← tell fired 34 4 b
  return (← old.next.view 3).report.state == .dead && old.next.alarms.isEmpty &&
    old.book.entries.isEmpty && old.changed.isEmpty

#guard expired = some true

-- A misses C before its alarm fires. A counts once even if D relays
-- A's miss back to it. The timer it saved at 5 ms is now stale.
private def localMiss : Option (List Alarm) := do
  let out ← both
  let ping ← out.book.step out.next 8 (.probe 3 [2])
  let lost ← ping.book.step ping.next 18 (.timeout (← ping.next.peer.timer))
  let localClaim : Claim := ⟨rumor, 1⟩
  guard (lost.book.entries.map Witness.claim == [b, d, localClaim])

  let echo ← tell lost 20 4 localClaim
  guard (echo.send.map Prod.snd == [[localClaim]])
  guard (echo.book.entries.length == 3)

  let stale ← echo.book.step echo.next 45 (.expire ⟨1, 3, 0, 45⟩)
  guard (stale.changed.isEmpty && stale.fired.isEmpty)
  return stale.next.alarms

#guard localMiss = some [⟨1, 3, 0, 25⟩]

-- Deliver a second origin on the tick before, on and after the new
-- deadline. The ACK on that same step must carry the latest news.
private def late (now : Nat) : Option (List Alarm × List Report × List Claim) := do
  let out ← tell (← first) now 4 d
  let [(ack, origins)] := out.send | none
  return (out.fired, ack.reports, origins)

#guard late 32 = some ([], [(Owner.join 1).report, rumor], [b])
#guard late 33 = some ([⟨1, 3, 0, 33⟩], [(Owner.join 1).report, ⟨3, 0, .dead⟩], [])
#guard late 40 = late 33

-- C raises its incarnation during A's probe. A delayed miss, B's old
-- suspicion and a delayed alarm all name the previous incarnation.
private def newRound : Option (List Alarm × List Witness) := do
  let out ← both
  let ping ← out.book.step out.next 8 (.probe 3 [])
  let alive ← ping.book.step ping.next 9 (.notice ⟨3, 1, .alive⟩)
  guard (alive.book.entries.isEmpty && alive.next.alarms.isEmpty)

  let fresh := { rumor with incarnation := 1 }
  let again ← tell alive 10 2 ⟨fresh, 2⟩
  let lost ← again.book.step again.next 18 (.timeout (← ping.next.peer.timer))
  let old ← tell lost 19 4 d
  let later ← old.book.step old.next 33 (.expire ⟨1, 3, 0, 33⟩)

  return (later.next.alarms, later.book.entries)

#guard newRound = some ([⟨1, 3, 1, 50⟩], [⟨⟨⟨3, 1, .suspect⟩, 2⟩, 2⟩])

-- Decline the whole packet, including its answer, on a missing,
-- surplus, unknown, swapped or mismatched origin.
private def accept (reports : List Report) (origins : List Claim) : Option Bool := do
  let out ← Suspicion.step {} (← start) 0 (.probe 2 [])
  let probe := (← out.next.peer.pending).probe
  let ack := Event.receive 2 ⟨⟨1, .ack probe⟩, reports⟩

  let heard ← out.book.step out.next 2 ack origins
  return (← heard.result).outcome == .answered none

private def other : Claim := ⟨⟨4, 0, .suspect⟩, 2⟩

#guard accept [rumor, other.report] [b, other] = some true
#guard accept [rumor, other.report] [other, b] = none
#guard accept [rumor] [] = none
#guard accept [] [b] = none
#guard accept [rumor] [⟨rumor, 3⟩] = none
#guard accept [rumor] [⟨rumor, 9⟩] = none
#guard accept [rumor] [⟨{ rumor with incarnation := 1 }, 2⟩] = none

-- A loss still spends a copy. Alternate the two origins, then try
-- sending again after a duplicate.
private def sends : List (List Claim) :=
  let book := (({} : Suspicion).add b).add d
  let g := Gossip.record { copies := 2 } rumor
  let p : Packet := ⟨2, .ping ⟨1, 7, 1, 2⟩⟩
  let (after, next, batch) := book.pack g 1 [p, p, p, p, p]
  let (_, _, last) := (after.add b).pack next 1 [p]

  (batch ++ last).map Prod.snd

#guard sends = [[b], [d], [b], [d], [], []]

-- Two suspicions on one ping reach their new deadlines together.
-- Process both alarms before packing the ACK.
private def together : Option (List Alarm × List Report × List Claim) := do
  let out ← first
  let second ← out.book.step out.next 5 (.notice other.report) [other]
  let packet : Packet := ⟨1, .ping ⟨2, 1, 3, 1⟩⟩
  let event := Event.receive 2 ⟨packet, [other.report, rumor]⟩

  let late ← second.book.step second.next 33 event [⟨other.report, 3⟩, d]
  let [(ack, origins)] := late.send | none
  guard (late.book.entries.isEmpty && late.next.alarms.isEmpty)
  return (late.fired, late.changed.map View.report ++ ack.reports, origins)

#guard together = some ([⟨1, 3, 0, 33⟩, ⟨1, 4, 0, 33⟩],
  [⟨3, 0, .dead⟩, ⟨4, 0, .dead⟩, (Owner.join 1).report, ⟨3, 0, .dead⟩], [])

private def full := ((({} : Suspicion).add b).add d).add ⟨rumor, 1⟩

#guard full.add ⟨rumor, 5⟩ = full
#guard (full.retime ⟨1, rumor, 4, 40⟩).alarm = some ⟨1, 3, 0, 24⟩

end HistoryTests.LifeguardSuspicion
