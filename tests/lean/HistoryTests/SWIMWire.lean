import QuorumKit.SWIM.History.Wire

/-!
# Can a short ACK stop A's timer?

C answers probe 258. The last report loses a byte. A needs the
whole packet before it can count the ACK or change a row.
-/

namespace HistoryTests.SWIMWire
open QuorumKit.SWIM

private def id : Probe := ⟨1, 7, 258, 3⟩
private def news : List Report := [⟨3, 8, .alive⟩, ⟨2, 9, .left⟩]
private def ack : Datagram := ⟨⟨1, .ack id⟩, news⟩

-- SWIM1, C, ACK, two reports, A, observer A, boot 7, probe 258, C.
private def bytes : ByteArray := ⟨#[
  83, 87, 73, 77, 49, 0, 0, 0, 0, 0, 0, 0, 3, 2, 2,
  0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1,
  0, 0, 0, 0, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 1, 2,
  0, 0, 0, 0, 0, 0, 0, 3,
  0, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 8,
  3, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 9]⟩

#guard Wire.encode 3 ack = some bytes
#guard Wire.decode 3 bytes = some ack
#guard Wire.decode 2 bytes = none
#guard Wire.decode 3 (bytes.push 0) = none
#guard (List.range bytes.size).all fun n => (Wire.decode 3 (bytes.extract 0 n)).isNone

#guard Wire.decode 3 (bytes.set! 4 50) = none
#guard Wire.decode 3 (bytes.set! 12 1) = none
#guard Wire.decode 3 (bytes.set! 13 4) = none
#guard Wire.decode 3 (bytes.set! 14 1) = none
#guard Wire.decode 3 (bytes.set! 14 3) = none
#guard Wire.decode 3 (bytes.set! 72 4) = none

private def settings : Settings := { wait := 3, period := 10, grace := 20, copies := 2, room := 2 }
private def start := Detector.start settings 1 7 0 [⟨2, 0, .alive⟩, ⟨3, 7, .alive⟩]
private def waiting := start.bind fun d =>
  { d with peer.sequence := 257 }.step 0 (.probe 3 [2])

private def hear (raw : ByteArray) := waiting.bind fun step => step.next.receive 2 3 raw

#guard ((hear bytes).bind (·.result)).map (·.probe) = some id
#guard (hear bytes).map (fun step => step.changed.map View.report) = some news.reverse
#guard (hear (bytes.extract 0 88)).isNone
#guard (hear (bytes.set! 72 4)).isNone
#guard (hear (bytes.set! 22 2)).isNone  -- Wrong destination.
#guard (hear (bytes.set! 80 3)).isNone  -- Two reports about C.
#guard (hear (bytes.set! 80 4)).isNone  -- Unknown subject.

private def last : Nat := 2^64 - 1
private def full : Datagram :=
  ⟨⟨last, .forwarded ⟨last, last, last, 0⟩⟩, (List.range 64).map fun n => ⟨n, last, .suspect⟩⟩

#guard (Wire.encode 1 full).map ByteArray.size = some 1143
#guard (Wire.encode 1 full).bind (Wire.decode 1) = some full
#guard (Wire.encode 1 full).bind (fun data => Wire.decode 1 (data.push 0)) = none
#guard Wire.encode 1 { full with reports := ⟨64, 0, .dead⟩ :: full.reports } = none

#guard Wire.encode (2^64) ack = none
#guard Wire.decode (2^64 + 3) bytes = none
#guard Wire.encode 3 { ack with packet.to := 2^64 } = none
#guard Wire.encode 3 ⟨⟨1, .ack { id with sequence := 2^64 }⟩, []⟩ = none
#guard Wire.encode 3 ⟨⟨1, .ack { id with boot := 2^64 }⟩, []⟩ = none
#guard Wire.encode 3 ⟨⟨1, .ack { id with observer := 2^64 }⟩, []⟩ = none
#guard Wire.encode 3 ⟨⟨1, .ack { id with subject := 2^64 }⟩, []⟩ = none
#guard Wire.encode 3 { ack with reports := [⟨3, 2^64, .alive⟩] } = none
#guard Wire.encode 3 { ack with reports := [⟨2^64, 8, .dead⟩] } = none

end HistoryTests.SWIMWire
