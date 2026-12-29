import QuorumKit.SWIM.History

/-!
# Does the last copy leave C in the dark?

A suspects B and C. Give A one slot for gossip. A should warn C on a
ping to C, even if B's name comes first and C's last copy went to D.
-/

namespace HistoryTests.LifeguardBuddy
open QuorumKit.SWIM QuorumKit.SWIM.Lifeguard

private def settings : Settings := { wait := 3, period := 10, grace := 20, copies := 1, room := 1 }
private def a := (Owner.join 1).report
private def b : Report := ⟨2, 0, .suspect⟩
private def c : Report := ⟨3, 0, .suspect⟩
private def live : Report := ⟨3, 1, .alive⟩
private def id : Probe := ⟨1, 7, 1, 3⟩
private def ping : Packet := ⟨3, .ping id⟩
private def direct : Timer := ⟨id, .direct, 4⟩

private def start (room : Nat) : Option Detector := do
  let peers := [2, 3, 4].map fun n => (Owner.join n).report
  let desk ← Detector.start { settings with room } 1 7 0 peers
  let one ← Buddy.step desk 0 (.notice b)
  let two ← Buddy.step one.next 1 (.notice c)
  return two.next

private def probe (room : Nat) := do
  Buddy.step (← start room) 1 (.probe 3 [2, 4])

#guard (probe 0).map (·.send) = some [⟨ping, []⟩]
#guard (probe 1).map (·.send) = some [⟨ping, [c]⟩]
#guard (probe 2).map (·.send) = some [⟨ping, [c, a]⟩]
#guard (probe 4).map (·.send) = some [⟨ping, [c, a, b]⟩]
#guard (probe 1).map (·.next.gossip.pending) = some [⟨a, 0⟩, ⟨b, 0⟩]
#guard (probe 2).map (·.next.gossip.pending) = some [⟨b, 0⟩]
#guard (probe 1).map (·.next.peer.timer) = some (some direct)
#guard (probe 1).map (·.next.alarms) = some [⟨1, 2, 0, 20⟩, ⟨1, 3, 0, 21⟩]

-- Drop A's ping. A's request to B gets the ordinary first report.
-- A has spent that report by the time it asks D.
private def ask := (probe 1).bind fun out => Buddy.step out.next 4 (.timeout direct)

#guard ask.map (·.send) = some [⟨⟨2, .request id⟩, [a]⟩, ⟨⟨4, .request id⟩, [b]⟩]
#guard ask.map (·.next.gossip.pending) = some []

-- D asks A to check C twice during A's probe. Every ping carries
-- the warning, even if the network loses the first one.
private def other : Probe := ⟨4, 5, 9, 3⟩
private def help (reports : List Report) := Event.receive 4 ⟨⟨1, .request other⟩, reports⟩
private def once := ask.bind fun out => Buddy.step out.next 5 (help [])
private def twice := once.bind fun out => Buddy.step out.next 6 (help [])

#guard once.map (·.send) = some [⟨⟨3, .ping other⟩, [c]⟩]
#guard twice.map (·.send) = once.map (·.send)
#guard twice.map (·.next.gossip.entries) = some [⟨a, 1⟩, ⟨b, 1⟩, ⟨c, 3⟩]
#guard twice.map (·.next.peer.timer) = some (some ⟨id, .indirect, 11⟩)
#guard (twice.bind fun out => Buddy.step out.next 5 (help [])).isNone
#guard (twice.bind fun out => Buddy.step out.next 6 (help [c, live])).isNone

-- A learns the suspicion from the very request that asks it to ping C.
private def request : Option Detector.Result := do
  let peers := [3, 4].map fun n => (Owner.join n).report
  let desk ← Detector.start settings 1 7 0 peers
  Buddy.step desk 1 (help [c])

#guard request.map (·.send) = some [⟨⟨3, .ping other⟩, [c]⟩]
#guard request.map (·.next.alarms) = some [⟨1, 3, 0, 21⟩]

-- Use the row after processing D's request. An old report cannot
-- restore the warning and an expired alarm cannot earn a slot.
private def answer := once.bind fun out => Buddy.step out.next 6 (help [live])
private def stale := answer.bind fun out => Buddy.step out.next 7 (help [c])
private def newer := { c with incarnation := 1 }
private def fresh := stale.bind fun out => Buddy.step out.next 8 (help [newer])

#guard answer.map (·.send) = some [⟨⟨3, .ping other⟩, [live]⟩]
#guard stale.map (·.send) = some [⟨⟨3, .ping other⟩, []⟩]
#guard fresh.map (·.send) = some [⟨⟨3, .ping other⟩, [newer]⟩]
#guard fresh.map (·.next.alarms) = some [⟨1, 2, 0, 20⟩, ⟨1, 3, 1, 28⟩]

private def expired : Option (List Datagram) := do
  let out ← Buddy.step (← start 1) 21 (.expire ⟨1, 3, 0, 21⟩)
  return (← Buddy.step out.next 22 (help [])).send

#guard expired = some [⟨⟨3, .ping other⟩, [a]⟩]

-- Even when B and C are suspects, a reply to B follows gossip order.
private def reply := (start 1).bind fun desk =>
  Buddy.step desk 2 (.receive 2 ⟨⟨1, .ping ⟨2, 3, 4, 1⟩⟩, []⟩)

#guard reply.map (·.send) = some [⟨⟨2, .ack ⟨2, 3, 4, 1⟩⟩, [a]⟩]

-- Address each message to the suspect. Only the ping can earn a slot
-- and its probe must name that same suspect.
#guard (start 1).any fun desk =>
  let messages : List Message := [.request id, .ack id, .forwarded id]
  messages.all fun msg => (Buddy.warning desk ⟨3, msg⟩).isNone
#guard (start 1).any fun desk => (Buddy.warning desk ⟨2, .ping id⟩).isNone

-- Zero gossip copies still leave room for the warning. An ordinary
-- ACK finishes the probe and leaves the suspicion in place.
private def silent : Option (List Alarm) := do
  let desk ← Detector.start { settings with copies := 0 } 1 7 0 [(Owner.join 3).report]
  let rumor ← Buddy.step desk 1 (.notice c)
  let check ← Buddy.step rumor.next 2 (.probe 3 [])
  guard (check.send == [⟨ping, [c]⟩])

  let done ← Buddy.step check.next 3 (.receive 3 ⟨⟨1, .ack id⟩, []⟩)
  guard (done.result == some ⟨id, 2, 12, 3, .answered none⟩)
  return done.next.alarms

#guard silent = some [⟨1, 3, 0, 21⟩]

-- C hears about itself on a helper ping and advances once. Deliver
-- both copies over SWIM1 and return the first ACK to the helper.
private def exchange : Option (List Alarm × List Datagram) := do
  let helper ← once
  let [data] := helper.send | none
  let bytes ← Wire.encode 1 data
  let event := Event.receive 1 (← Wire.decode 1 bytes)

  let printer ← Detector.start settings 3 1 0 [a, (Owner.join 4).report]
  let reply ← Buddy.step printer 6 event
  let [ack] := reply.send | none
  guard (ack == ⟨⟨1, .ack other⟩, [live]⟩)

  let duplicate ← Buddy.step reply.next 7 event
  guard (duplicate.next.owner.report == live && duplicate.send.map Datagram.reports == [[]])

  let back ← Buddy.step helper.next 7 (.receive 3 ack)
  return (back.next.alarms, back.send)

#guard exchange = some ([⟨1, 2, 0, 20⟩], [⟨⟨4, .forwarded other⟩, [live]⟩])

end HistoryTests.LifeguardBuddy
