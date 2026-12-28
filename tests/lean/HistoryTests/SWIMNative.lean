import QuorumKit.SWIM.History.Native

/-!
# Can A set the last timer on its clock?

A waits three ticks before asking for help and ten before reporting
its miss. Start with nine ticks left. Expect no ping. Try again with
ten and check what happens when the suspicion needs another twenty.
-/

namespace HistoryTests.SWIMNative
open QuorumKit.SWIM QuorumKit.SWIM.Native

private def b := report 2 0 0
private def c := report 3 7 0
private def start := openPeer 1 5 0 3 10 20 2 2 #[b, c]
private def ping := start.bind fun a => probe a 10 3 #[2]
private def first : Array UInt64 := #[0, 1, 3, 5, 1, 0, 13]
private def last : Array UInt64 := #[1, 1, 3, 5, 1, 0, 20]
private def alarm : Array UInt64 := #[2, 1, 3, 0, 0, 7, 40]
private def ask := ping.bind fun a => timeout a 13 first
private def miss := ask.bind fun a => timeout a 20 last
private def expire := miss.bind fun a => timeout a 40 alarm

#guard status start = 0
#guard status (openPeer 1 5 0 3 10 20 2 65 #[]) = 1
#guard status (openPeer 1 5 0 3 10 20 2 2 #[b, b]) = 1
#guard status (openPeer 1 5 0 3 10 20 2 2 #[report 3 7 4]) = 1
#guard start.toOption.map changes = some #[#[1, 2, 0, 0, 0], #[1, 3, 7, 0, 0]]
#guard (openPeer 1 5 10 3 10 20 2 2 #[report 3 7 1]).toOption.map timers =
  some #[#[2, 1, 3, 0, 0, 7, 30]]

#guard ping.toOption.map timers = some #[first]
#guard ask.toOption.map timers = some #[last]
#guard (ask.bind fun a => timeout a 14 first).toOption.map timers = some #[last]
#guard (ask.bind fun a => timeout a 19 last).toOption.map timers = some #[last]
#guard status (ask.bind fun a => timeout a 20 (last.set! 0 3)) = 1
#guard status (ask.bind fun a => timeout a 20 (last.set! 5 7)) = 1
#guard status (ask.bind fun a => timeout a 20 (last.push 0)) = 1
#guard status (ask.bind fun a => timeout a 20 #[]) = 1
#guard status (ask.bind fun a => probe a 20 3 #[]) = 1

#guard miss.toOption.map timers = some #[alarm]
#guard miss.toOption.map changes = some #[#[1, 3, 7, 1, 20]]
#guard miss.toOption.map result = some #[0, 1, 3, 5, 1, 7, 10, 20, 20, 0]
#guard (miss.bind fun a => timeout a 40 (alarm.set! 5 6)).toOption.map timers = some #[alarm]
#guard expire.toOption.map changes = some #[#[1, 3, 7, 2, 40]]
#guard expire.toOption.map timers = some #[]
#guard expire.toOption.map result = some #[]
#guard (expire.bind fun a => notice a 41 3 8 0).toOption.map changes = some #[#[1, 3, 8, 0, 41]]

-- One direct reply, one forwarded copy and one late copy with a refutation.
private def id : Probe := ⟨1, 5, 1, 3⟩
private def ack := (Wire.encode 3 ⟨⟨1, .ack id⟩, [⟨3, 8, .alive⟩]⟩).getD ByteArray.empty
private def relay := (Wire.encode 2 ⟨⟨1, .forwarded id⟩, []⟩).getD ByteArray.empty
private def direct := ping.bind fun a => receive a 12 3 ack
private def relayed := ask.bind fun a => receive a 16 2 relay
private def late := miss.bind fun a => receive a 24 3 ack

#guard status (ping.bind fun a => receive a 12 2 ack) = 1
#guard status (ping.bind fun a => receive a 12 3 (ack.push 0)) = 1
#guard direct.toOption.map result = some #[1, 1, 3, 5, 1, 7, 10, 20, 12, 0]
#guard direct.toOption.map changes = some #[#[1, 3, 8, 0, 12]]
#guard relayed.toOption.map result = some #[2, 1, 3, 5, 1, 7, 10, 20, 16, 2]
#guard late.toOption.map changes = some #[#[1, 3, 8, 0, 24]]
#guard late.toOption.map result = some #[]
#guard late.toOption.map timers = some #[]

private def endTime : UInt64 := 0xffff_ffff_ffff_ffff
private def edge := start.bind fun a => probe a (endTime - 10) 3 #[]

#guard status (start.bind fun a => probe a (endTime - 9) 3 #[]) = 2
#guard status edge = 0
#guard status (edge.bind fun a => receive a endTime 3 ack) = 0
#guard status (edge.bind fun a => timeout a endTime (first.set! 6 (endTime - 7))) = 2
#guard status (start.bind fun a => notice a (endTime - 19) 3 7 1) = 2
#guard status (start.bind fun a => notice a (endTime - 20) 3 7 1) = 0
#guard status (start.bind fun a => probe { a with next.peer.sequence := endTime.toNat } 0 3 #[]) = 2

-- A would have to wrap its incarnation to answer this suspicion.
-- Check it even when A sends no copies of the report.
private def quiet := openPeer 1 5 0 3 10 20 0 1 #[c]
private def news := (Wire.encode 3 ⟨⟨1, .ping ⟨3, 1, 1, 1⟩⟩,
    [⟨1, endTime.toNat, .suspect⟩]⟩).getD ByteArray.empty

#guard status (quiet.bind fun a =>
  receive { a with next.owner.incarnation := endTime.toNat } 1 3 news) = 2

end HistoryTests.SWIMNative
