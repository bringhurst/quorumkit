import QuorumKit.SWIM.Lifeguard.Buddy
import QuorumKit.SWIM.Lifeguard.Probe
import QuorumKit.SWIM.Lifeguard.Suspicion
import QuorumKit.SWIM.Wire

/-!
# What can a desk do when it wakes up?

Run one detector event. Give the host the new desk, its observations and
any outgoing packets. Keep the original timer and the authenticated sender
through a pause. Only the host knows how long a packet took to arrive.
-/

namespace SwimDesk
open QuorumKit.SWIM QuorumKit.SWIM.Lifeguard

inductive Policy where
  | basic
  | pace
  | confirm
  | buddy
  deriving DecidableEq

inductive Payload where
  | swim (bytes : ByteArray) (claims : List Claim)
  | nack (id : Probe)

structure Desk where
  detector : Detector
  policy : Policy
  pace : Pace := {}
  book : Suspicion := {}

structure Outgoing where
  dst : Node
  payload : Payload
  label : String

structure Step where
  next : Desk
  lines : Array String := #[]
  send : Array Outgoing := #[]

def start (node room : Nat) (policy : Policy) : Except String Desk := do
  let settings : Settings := { wait := 3, period := 10, grace := 20, copies := 3, room }
  let others := ([0, 1, 2, 3].erase node).map fun n => (Owner.join n).report
  let some d := Detector.start settings node 1 0 others | throw "Bad starting reports"

  return { detector := d, policy }

private def Desk.advance (desk : Desk) (now : Nat) (event : Event)
    (claims : List Claim) : Option (Pace × Suspicion.Effects) := do
  let d := desk.detector
  if desk.policy = .confirm then
    return (desk.pace, ← desk.book.step d now event claims)

  guard claims.isEmpty
  let (pace, out) ← match desk.policy with
    | .pace => desk.pace.step d now event
    | .buddy => (Buddy.step d now event).map (desk.pace, ·)
    | _ => (d.step now event).map (desk.pace, ·)

  return (pace, {
    book := {}, next := out.next, result := out.result, changed := out.changed
    send := out.send.map (·, []) })

private def report (r : Report) : String :=
  let state := match r.state with
    | .alive => "alive"
    | .suspect => "suspect"
    | .dead => "dead"
    | .left => "left"
  s!"{r.subject}:{r.incarnation}:{state}"

private def probeId (id : Probe) : String :=
  s!"{id.observer}:{id.boot}:{id.sequence}:{id.subject}"

private def message (m : Message) : String :=
  let (kind, id) := match m with
    | .ping id => ("ping", id)
    | .request id => ("request", id)
    | .ack id => ("ack", id)
    | .forwarded id => ("forwarded", id)

  s!"{kind} {probeId id}"

private def hex (bytes : ByteArray) : String :=
  bytes.foldl (fun s b => (s.push (b.toNat / 16).digitChar).push (b.toNat % 16).digitChar) ""

private def Desk.datagram (desk : Desk) (data : Datagram) (claims : List Claim) :
    Except String Outgoing := do
  if desk.policy = .confirm then
    unless Suspicion.valid desk.detector data.reports claims do
      throw "Missing or invalid suspicion origin"

  let some bytes := Wire.encode desk.detector.peer.localId data | throw "Cannot encode packet"
  let head := message data.packet.message
  let news := data.reports.foldl (fun acc r => acc ++ " " ++ report r) head
  let line := claims.foldl (fun acc c => acc ++ s!" from:{c.source}") news

  return ⟨data.packet.to, .swim bytes claims, s!"{line} {hex bytes}"⟩

private def Desk.step (desk : Desk) (now : Nat) (event : Event) (label : String)
    (claims : List Claim := []) : Except String Step := do
  let node := desk.detector.peer.localId
  let some (after, out) := desk.advance now event claims | throw s!"Refused {now} {node} {label}"
  let next : Desk := ⟨out.next, desk.policy, after, out.book⟩
  let mut lines := #[s!"{now} {node} {label}"]

  if desk.policy = .pace then
    if let .probe .. := event then
      let some a := out.next.peer.pending | throw "Missing attempt"
      lines := lines.push s!"{now} {node} pace {desk.pace.score.val} {a.askAt} {after.nextProbe}"

  if let some r := out.result then
    let outcome := match r.outcome with
      | .missed => "miss"
      | .answered none => "direct"
      | .answered (some helper) => s!"via:{helper}"
    lines := lines.push s!"{r.observedAt} {node} result {r.probe.sequence} {r.probe.subject} {r.started} {r.deadline} {outcome}"

  if desk.detector.owner != out.next.owner then
    lines := lines.push s!"{now} {node} refute {report out.next.owner.report}"

  -- A confirmation can shorten an alarm past the current time. Record
  -- that expiration before the changed row, just like a timer callback.
  for row in out.changed do
    if let some a := out.fired.find? (·.subject == row.report.subject) then
      lines := lines.push s!"{now} {node} alarm {a.subject} {a.incarnation} {a.due}"
    lines := lines.push s!"{row.observedAt} {row.observer} see {report row.report}"

  if desk.policy = .confirm then
    for a in out.next.alarms do
      if a ∉ desk.detector.alarms then
        lines := lines.push s!"{now} {node} watch {a.subject} {a.incarnation} {a.due}"

  let send ← out.send.mapM fun (data, origins) => next.datagram data origins
  return ⟨next, lines, send.toArray⟩

def Desk.timeout (desk : Desk) (now : Nat) (t : Timer) : Except String Step :=
  desk.step now (.timeout t) s!"timeout {t.probe.sequence} {t.due}"

def Desk.expire (desk : Desk) (now : Nat) (a : Alarm) : Except String Step :=
  desk.step now (.expire a) s!"alarm {a.subject} {a.incarnation} {a.due}"

def Desk.remind (desk : Desk) (now : Nat) : Step :=
  let (pace, due) := desk.pace.tick now
  let send := due.map fun id => ⟨id.observer, .nack id, s!"nack {probeId id}"⟩

  { next := { desk with pace }, send := send.toArray }

def Desk.receive (desk : Desk) (now number sender : Nat) (payload : Payload) : Except String Step := do
  let label := s!"receive {number}"
  match payload with
  | .swim bytes claims =>
    let some data := Wire.decode sender bytes | throw s!"Cannot decode packet {number}"
    desk.step now (.receive sender data) label claims
  | .nack id =>
    let pace := desk.pace.nack desk.detector now sender id
    return { next := { desk with pace }, lines := #[s!"{now} {desk.detector.peer.localId} {label}"] }

def Desk.probe (desk : Desk) (now : Nat) (sample : List Nat) : Except String Step := do
  let subject :: helpers := sample | return { next := desk }
  let label := String.intercalate " " (sample.map toString)

  desk.step now (.probe subject helpers) s!"probe {label}"

def Desk.idle (desk : Desk) : Bool :=
  desk.detector.peer.timer.isNone && desk.detector.alarms.isEmpty &&
    desk.pace.reminders.isEmpty && desk.pace.waiting.isEmpty

end SwimDesk
