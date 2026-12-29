import QuorumKit.SWIM.History

/-!
# What if the printer answers just after B sends a NACK?

B gives up at 7 ms. C answers a tick later. Expect A to count the
answer at 9 ms and to wait until 10 ms before probing again.
-/

namespace HistoryTests.LifeguardProbe
open QuorumKit.SWIM QuorumKit.SWIM.Lifeguard

private def settings : Settings := { wait := 3, period := 10, grace := 20, copies := 3, room := 2 }
private def id : Probe := ⟨1, 7, 1, 3⟩
private def a := Detector.start settings 1 7 0 ([2, 3, 4].map fun n => (Owner.join n).report)
private def first := a.bind fun d => Pace.step {} d 0 (.probe 3 [2, 4])
private def ask := first.bind fun (p, out) => p.step out.next 3 (.timeout ⟨id, .direct, 3⟩)

-- A slept through both timers. Nobody owes it a NACK.
private def slept := first.bind fun (p, out) => p.step out.next 36 (.timeout ⟨id, .direct, 3⟩)

#guard (slept.map (·.1.score.val)) = some 1
#guard (slept.map (·.2.send)) = some []
#guard (ask.map (·.1.waiting)) = some [4, 2]
#guard (ask.map fun (p, out) => (p.nack out.next 8 2 id).waiting) = some [4]

private def miss (replies : List Node) : Option Nat := do
  let (p, out) ← ask
  let heard := replies.foldl (fun acc n => acc.nack out.next 8 n id) p

  let (after, _) ← heard.step out.next 10 (.timeout ⟨id, .indirect, 10⟩)
  guard after.waiting.isEmpty
  return after.score.val

#guard miss [] = some 2
#guard miss [2, 2, 3] = some 2
#guard miss [4, 2, 4] = some 1

-- A can learn that B tried only during this probe's indirect phase.
private def ignored : Option Bool := do
  let (early, probe) ← first
  let (p, out) ← ask
  let wrong := [{ id with observer := 4 }, { id with subject := 2 },
    { id with boot := 6 }, { id with sequence := 0 }]

  return early.nack probe.next 2 2 id == early &&
    p.nack out.next 2 2 id == p && p.nack out.next 10 2 id == p &&
    p.nack out.next 8 3 id == p && wrong.all (fun old => p.nack out.next 8 2 old == p)

#guard ignored = some true

private def b := Detector.start settings 2 8 0 ([1, 3, 4].map fun n => (Owner.join n).report)
private def helping := b.bind fun d => Pace.step {} d 4 (.receive 1 ⟨⟨2, .request id⟩, []⟩)
private def ack (probe : Probe) := Event.receive 3 ⟨⟨2, .ack probe⟩, []⟩

-- A repeated request keeps the original deadline. D asks about the same C.
private def reminders : Option (List Probe × List Probe) := do
  let (p, out) ← helping
  let (p, again) ← p.step out.next 5 (.receive 1 ⟨⟨2, .request id⟩, []⟩)
  let other := { id with observer := 4 }
  let (p, both) ← p.step again.next 5 (.receive 4 ⟨⟨2, .request other⟩, []⟩)

  guard ((p.tick 6).2.isEmpty && (p.tick 7).2 == [id] && (p.tick 8).2 == [id, other])

  let (p, _) ← p.step both.next 6 (ack id)
  let (p, replies) := p.tick 8
  return (replies, (p.tick 9).2)

#guard reminders = some ([{ id with observer := 4 }], [])

-- B's base wait of five gives it four ticks to hear from C.
-- B uses its own score only for probes it starts.
private def slowHelper : Pace :=
  Pace.sent { score := 5 } 2 4 5 ⟨3, .ping id⟩

#guard (slowHelper.tick 7).2 = []
#guard (slowHelper.tick 8).2 = [id]

private def race (now : Nat) : Option (Option Outcome) := do
  let (p, out) ← helping
  let (p, [notice]) := p.tick 7 | none
  let (_, sent) ← p.step out.next 8 (ack id)
  let [packet] := sent.send | none

  let (p, asking) ← ask
  let p := p.nack asking.next 8 2 notice
  let (p, heard) ← p.step asking.next now (.receive 2 packet)
  guard (p.score == 0 && (p.step heard.next 9 (.probe 3 [])).isNone)
  return heard.result.map Observation.outcome

#guard race 9 = some (some (.answered (some 2)))
#guard race 10 = some none

-- At score zero the ACK earns nothing. The suspicion on that ACK
-- costs one point. The next probe starts at tick ten.
private def together : Option Bool := do
  let (p, out) ← ask
  let reply := Event.receive 3 ⟨⟨1, .ack id⟩, [⟨1, 0, .suspect⟩]⟩
  let (p, heard) ← p.step out.next 5 reply

  return (← heard.result).outcome == .answered none && heard.next.owner.report == ⟨1, 1, .alive⟩ &&
    p.score == 1 && p.nextProbe == 10 && p.waiting.isEmpty

#guard together = some true

-- Start above zero. The same two events now cancel each other out.
private def reply : Observation := ⟨id, 0, 10, 5, .answered none⟩

#guard (Pace.feedback { score := 2 } (some reply) true).score.val = 2
#guard (Pace.feedback { score := 8 } (some reply) true).score.val = 8

-- Refuting two copies of the same suspicion costs one point. Both the
-- active timer and the earliest start stay on their original schedule.
private def refute : Option (Nat × Nat × Nat) := do
  let (p, out) ← first
  let ping := Event.receive 2 ⟨⟨1, .ping ⟨2, 8, 1, 1⟩⟩, [⟨1, 0, .suspect⟩]⟩
  let (p, raised) ← p.step out.next 1 ping
  let (p, same) ← p.step raised.next 2 ping
  guard (p.score == 1 && p.nextProbe == 10 && same.next.peer.timer == out.next.peer.timer)

  let (p, lost) ← p.step same.next 10 (.timeout ⟨id, .direct, 3⟩)
  let (p, slow) ← p.step lost.next 10 (.probe 4 [])
  let active ← slow.next.peer.pending
  let (p, ok) ← p.step slow.next 12 (.receive 4 ⟨⟨1, .ack active.probe⟩, []⟩)
  guard (p.score == 1 && p.nextProbe == 40 && (p.step ok.next 39 (.probe 3 [])).isNone)

  let (_, later) ← p.step ok.next 40 (.probe 3 [])
  return (active.askAt, active.deadline, (← later.next.peer.pending).deadline)

#guard refute = some (19, 40, 60)

private def missAgain (pace : Pace) := pace.feedback (some ⟨id, 0, 10, 10, .missed⟩) false
private def maxed := (List.range 15).foldl (fun p _ => missAgain p) ({} : Pace)

#guard maxed.score.val = 8
#guard (maxed.tune settings) = { settings with wait := 27, period := 90 }
#guard (maxed.feedback none true).score.val = 8
#guard (maxed.feedback (some ⟨id, 0, 10, 9, .answered none⟩) false).score.val = 7

end HistoryTests.LifeguardProbe
