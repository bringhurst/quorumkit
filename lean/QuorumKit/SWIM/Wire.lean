import QuorumKit.Foundation.BigEndian
import QuorumKit.SWIM.Detector

/-!
# Will a short ACK stop the timer?

C answers A with two reports. Drop the last byte of the second report.
A should keep waiting and learn nothing from the first report.

This is QuorumKit's format for the probe messages in SWIM §3.1 and
piggybacked reports in §4.1. The host authenticates the sender and
protects the whole datagram. The sender can be a helper on the route.
-/

namespace QuorumKit.SWIM
namespace Wire

/-- A 55-byte header and up to 64 reports of 17 bytes each. -/
def maxSize := 55 + 64 * 17

def fits (sender : Node) (d : Datagram) : Bool :=
  let p := d.packet.message.probeId
  decide (d.reports.length ≤ 64 ∧ sender < 2^64 ∧ d.packet.to < 2^64 ∧
    p.observer < 2^64 ∧ p.boot < 2^64 ∧ p.sequence < 2^64 ∧ p.subject < 2^64) &&
    d.reports.all fun r => decide (r.subject < 2^64 ∧ r.incarnation < 2^64)

def kind : Message → UInt8
  | .ping _ => 0
  | .request _ => 1
  | .ack _ => 2
  | .forwarded _ => 3

def word := Foundation.BigEndian.bytes 8

def report (r : Report) : List UInt8 :=
  r.state.rank.toUInt8 :: (word r.subject ++ word r.incarnation)

def body (d : Datagram) : List UInt8 :=
  let p := d.packet.message.probeId
  [kind d.packet.message, d.reports.length.toUInt8] ++ word d.packet.to ++
    word p.observer ++ word p.boot ++ word p.sequence ++ word p.subject ++
    d.reports.flatMap report

/-- The first 13 bytes name the format and the node sending this hop. -/
def encode (sender : Node) (d : Datagram) : Option ByteArray :=
  if fits sender d then
    some ("SWIM1".toUTF8.data.toList ++ word sender ++ body d).toByteArray
  else none

def readWord (input : List UInt8) : Nat × List UInt8 :=
  (Foundation.BigEndian.decode (input.take 8), input.drop 8)

def readReports : Nat → List UInt8 → Option (List Report)
  | 0, [] => some []
  | n + 1, tag :: rest => do
    let state ← match tag with
      | 0 => some Health.alive
      | 1 => some Health.suspect
      | 2 => some Health.dead
      | 3 => some Health.left
      | _ => none

    let (subject, rest) := readWord rest
    let (incarnation, rest) := readWord rest
    return ⟨subject, incarnation, state⟩ :: (← readReports n rest)
  | _, _ => none

def readBody : List UInt8 → Option Datagram
  | tag :: count :: rest => do
    guard (rest.length = 40 + count.toNat * 17)
    let (dst, rest) := readWord rest
    let (observer, rest) := readWord rest
    let (boot, rest) := readWord rest
    let (seq, rest) := readWord rest
    let (subject, rest) := readWord rest

    let id : Probe := ⟨observer, boot, seq, subject⟩
    let message ← match tag with
      | 0 => some (.ping id : Message)
      | 1 => some (.request id)
      | 2 => some (.ack id)
      | 3 => some (.forwarded id)
      | _ => none

    return ⟨⟨dst, message⟩, ← readReports count.toNat rest⟩
  | _ => none

/-- Rebuild the whole packet with the sender from the host. Check the
size before copying any bytes into a list. -/
def decode (sender : Node) (bytes : ByteArray) : Option Datagram := do
  guard (55 ≤ bytes.size ∧ bytes.size ≤ maxSize)
  let data ← readBody (bytes.data.toList.drop 13)
  guard (encode sender data = some bytes)
  return data

end Wire

/-- Check the destination, roster and report slots in the same step
as a local delivery. On refusal keep the detector and its timers. -/
def Detector.receive (d : Detector) (now : Nat) (sender : Node) (bytes : ByteArray) :
    Option Detector.Result := do
  let data ← Wire.decode sender bytes
  d.step now (.receive sender data)

end QuorumKit.SWIM
