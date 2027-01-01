import QuorumKit.SWIM.History

/-!
# What if the printer answers during a probe?

A probes C at incarnation 7. An old ACK brings news of 8. Lose every
reply to the new probe. Expect a miss and no new suspicion about C.
-/

namespace HistoryTests.SWIMDetector
open QuorumKit.SWIM

private def settings : Settings := { wait := 3, period := 10, grace := 20, copies := 2, room := 2 }
private def b : Report := ⟨2, 0, .alive⟩
private def c : Report := ⟨3, 7, .alive⟩
private def d : Report := ⟨4, 0, .alive⟩
private def suspect := { c with state := .suspect }
private def answer := { c with incarnation := 8 }
private def id : Probe := ⟨1, 5, 1, 3⟩
private def direct : Timer := ⟨id, .direct, 13⟩
private def last : Timer := ⟨id, .indirect, 20⟩
private def alarm : Alarm := ⟨1, 3, 7, 40⟩
private def start := Detector.start settings 1 5 10 [b, c, d]

#guard (Detector.start settings 1 5 10 [b, c, b]).isNone
#guard (Detector.start settings 1 5 10 [b, ⟨1, 0, .alive⟩]).isNone
#guard (Detector.start { settings with grace := 0 } 1 5 10 []).isNone
#guard (Detector.start { settings with wait := 0 } 1 5 10 [c]).isNone
#guard (Detector.start { settings with period := 8 } 1 5 10 [c]).isNone

private def probe := start.bind (·.step 10 (.probe 3 [2, 4]))
private def ask := probe.bind (·.next.step 13 (.timeout direct))
private def miss := ask.bind (·.next.step 20 (.timeout last))

#guard (start.bind (·.step 9 (.probe 3 []))).isNone
#guard (start.bind (·.step 10 (.probe 5 []))).isNone
#guard [[1], [2, 2], [3], [5]].all fun hs => (start.bind (·.step 10 (.probe 3 hs))).isNone
#guard (probe.bind (·.next.step 11 (.probe 4 []))).isNone
#guard (probe.map (·.next.sampled)) = some 7
#guard (probe.map (·.next.peer.timer)) = some (some direct)
#guard (ask.map (·.next.peer.timer)) = some (some last)
#guard (ask.map (·.send.map (·.packet.to))) = some [2, 4]
#guard (ask.map (·.send.map (·.reports))) = some [[⟨1, 0, .alive⟩], []]
#guard (miss.map (·.changed)) = some [⟨1, suspect, 20, 20⟩]
#guard (miss.map (·.next.alarms)) = some [alarm]
#guard (miss.bind (·.result)) = some ⟨id, 10, 20, 20, .missed⟩

-- A direct answer can beat the request for help. B needs the request.
private def ack : Datagram := ⟨⟨1, .ack id⟩, []⟩
private def viaB : Datagram := ⟨⟨1, .forwarded id⟩, []⟩
private def done := probe.bind (·.next.step 12 (.receive 3 ack))
private def relay := ask.bind (·.next.step 14 (.receive 2 viaB))

#guard (done.bind (·.result)) = some ⟨id, 10, 20, 12, .answered none⟩
#guard (done.map (·.next.peer.timer)) = some none
#guard (relay.bind (·.result)) = some ⟨id, 10, 20, 14, .answered (some 2)⟩
#guard ((probe.bind (·.next.step 12 (.receive 2 viaB))).map (·.next.peer.timer)) = some (some direct)
#guard ((probe.bind (·.next.step 12 (.receive 2 ack))).map (·.next.peer.timer)) = some (some direct)

-- A stale ACK carries fresh news. The timer still reports the miss on 7.
private def late (news : List Report) : Datagram :=
  ⟨⟨1, .ack { id with sequence := 0 }⟩, news⟩
private def heard := ask.bind (·.next.step 14 (.receive 3 (late [answer])))
private def delayed := heard.bind (·.next.step 90 (.timeout last))

#guard (heard.map (·.changed)) = some [⟨1, answer, 14, 20⟩]
#guard (heard.map (·.next.peer.timer)) = some (some last)
#guard (delayed.bind (·.result)) = some ⟨id, 10, 20, 90, .missed⟩
#guard (delayed.map (·.changed)) = some []
#guard (delayed.map (·.next.alarms)) = some []
#guard ((delayed.bind (·.next.step 90 (.timeout last))).map (·.result)) = some none

-- Check the whole datagram before changing a row or finishing the probe.
#guard (ask.bind (·.next.step 12 (.receive 3 ack))).isNone
#guard (ask.bind (·.next.step 14 (.receive 5 ack))).isNone
#guard (ask.bind (·.next.step 14 (.receive 3 { ack with packet.to := 2 }))).isNone
#guard [⟨9, 1, 1, 3⟩, ⟨1, 5, 1, 9⟩, ⟨3, 5, 1, 3⟩].all fun other =>
  (ask.bind (·.next.step 14 (.receive 3 ⟨⟨1, .ack other⟩, [answer]⟩))).isNone
#guard [[answer, b, d], [answer, c], [answer, ⟨9, 0, .alive⟩]].all fun news =>
  (ask.bind (·.next.step 14 (.receive 3 { ack with reports := news }))).isNone

-- C refutes A's suspicion on the ACK. A duplicate cannot spend another incarnation.
private def atC := Detector.start settings 3 9 10 [⟨1, 0, .alive⟩, b, d]
private def ping : Datagram := ⟨⟨3, .ping id⟩, [⟨3, 0, .suspect⟩]⟩
private def reply := atC.bind (·.step 11 (.receive 1 ping))
private def again := reply.bind (·.next.step 12 (.receive 1 ping))

#guard (reply.map (·.send)) = some [{ ack with reports := [⟨3, 1, .alive⟩] }]
#guard (again.map (·.send)) = reply.map (·.send)
#guard (again.map (·.next.gossip.pending)) = some []

-- No room for gossip. Deliver the ACK and leave every report in the queue.
private def tight := Detector.start { settings with room := 0 } 1 5 10 [b, c]
private def noRoom := tight.bind (·.step 10 (.probe 3 []))
private def emptyAck := noRoom.bind (·.next.step 11 (.receive 3 ack))

#guard (noRoom.map (·.send)) = some [⟨⟨3, .ping id⟩, []⟩]
#guard (emptyAck.bind (·.result)) = some ⟨id, 10, 20, 11, .answered none⟩
#guard (emptyAck.map (·.next.gossip.pending)) = some [⟨⟨1, 0, .alive⟩, 0⟩]

-- A stops with its first probe in flight. Trusted discovery starts a
-- new observer at the same clock reading. The alarm and final timeout
-- still tie at tick 20. Neither of A's tokens belongs to this observer.
private def restart := Detector.start settings 6 17 0 [b, suspect]
private def currentId : Probe := ⟨6, 17, 1, 3⟩
private def currentAsk : Timer := ⟨currentId, .direct, 13⟩
private def currentEnd : Timer := ⟨currentId, .indirect, 20⟩
private def suspectA : Alarm := ⟨1, 3, 7, 20⟩
private def againA := restart.bind (·.step 10 (.probe 3 [2]))
private def oldAsk := againA.bind (·.next.step 13 (.timeout direct))
private def asked := oldAsk.bind (·.next.step 13 (.timeout currentAsk))
private def oldEnd := asked.bind (·.next.step 20 (.timeout last))
private def oldAlarm := oldEnd.bind (·.next.step 20 (.expire suspectA))

#guard (oldAsk.map (·.send)) = some []
#guard (oldAsk.map (·.next.peer.timer)) = some (some currentAsk)
#guard (asked.bind (·.next.step 17 (.receive 2 viaB))).isNone
#guard (asked.bind (·.next.step 17 (.receive 3 { ack with reports := [answer] }))).isNone
#guard (oldEnd.map (·.result)) = some none
#guard (oldAlarm.map (·.next.peer.timer)) = some (some currentEnd)
#guard (oldAlarm.map (·.next.alarms)) = some [⟨6, 3, 7, 20⟩]

-- Accept the newer report separately from discovery. The pending
-- timeout still names the incarnation sampled before the update.
private def discovered := oldAlarm.bind (·.next.step 20 (.notice answer))
private def freshMiss := discovered.bind (·.next.step 20 (.timeout currentEnd))
#guard (discovered.map (·.changed)) = some [⟨6, answer, 20, 20⟩]
#guard (freshMiss.bind (·.result)) = some ⟨currentId, 10, 20, 20, .missed⟩
#guard (freshMiss.map (·.next.alarms)) = some []
#guard (freshMiss.map (·.next.sampled)) = some 7

-- An ACK at the deadline changes two rows. Report them in view order.
private def closing := ask.bind (·.next.step 20 (.receive 3 { ack with reports := [d, answer] }))
private def both := ask.bind (·.next.step 20 (.receive 3 { ack with reports :=
  [answer, { b with state := .suspect }] }))

#guard (closing.map (·.changed)) = some [⟨1, answer, 20, 20⟩]
#guard (both.map (·.result)) = some none
#guard (both.map (·.changed)) = some [⟨1, { b with state := .suspect }, 20, 20⟩, ⟨1, answer, 20, 20⟩]
#guard (both.map (·.next.alarms)) = some [⟨1, 2, 0, 40⟩]
#guard ((both.bind (·.next.step 20 (.timeout last))).map (·.changed)) = some []
#guard ((both.bind (·.next.step 20 (.timeout last))).bind (·.result)) = miss.bind (·.result)

-- A serves B during its own probe. A still has the same timer and sample.
private def other : Probe := ⟨2, 9, 3, 4⟩
private def help := probe.bind (·.next.step 11 (.receive 2 ⟨⟨1, .request other⟩, [answer]⟩))

#guard (help.map (·.send)) = some [⟨⟨4, .ping other⟩, [answer, ⟨1, 0, .alive⟩]⟩]
#guard (help.map (·.next.peer.timer)) = some (some direct)
#guard (help.map (·.next.sampled)) = some 7

-- A already suspects C. Keep the first alarm until a refutation or expiration.
private def duplicate := miss.bind (·.next.step 22 (.notice suspect))
private def early := duplicate.bind (·.next.step 39 (.expire alarm))
private def expired := early.bind (·.next.step 40 (.expire alarm))
private def recovered := early.bind (·.next.step 40 (.notice answer))

#guard (duplicate.map (·.changed)) = some []
#guard (early.map (·.next.alarms)) = some [alarm]
#guard (expired.map (·.changed)) = some [⟨1, { c with state := .dead }, 40, 20⟩]
#guard (expired.bind (·.next.step 41 (.probe 3 []))).isNone
#guard (expired.bind (·.next.step 41 (.probe 2 [3]))).isNone
#guard ((recovered.bind (·.next.step 41 (.expire alarm))).map (·.changed)) = some []
#guard (recovered.bind (·.next.step 41 (.probe 3 [2]))).isSome

-- The host can start with a suspicion and a leave. Only the suspicion gets a timer.
private def gone := (Owner.join 4).leave.report
private def joined := Detector.start settings 1 5 20 [b, suspect, gone]

#guard (joined.map (·.alarms)) = some [alarm]
#guard (joined.bind (·.step 21 (.probe 3 [2]))).isSome
#guard (joined.bind (·.step 21 (.probe 3 [4]))).isNone
#guard (joined.bind (·.step 21 (.probe 4 []))).isNone
#guard (joined.bind (·.step 21 (.notice ⟨5, 0, .alive⟩))).isNone
#guard ((joined.bind (·.step 21 (.notice d))).map (·.changed)) = some []

end HistoryTests.SWIMDetector
