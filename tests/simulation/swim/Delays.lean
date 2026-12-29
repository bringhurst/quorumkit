import QuorumKit.SWIM
import QuorumKit.SWIM.Lifeguard.Buddy
import QuorumKit.SWIM.Lifeguard.Probe
import QuorumKit.SWIM.Lifeguard.Suspicion

/-!
# How fast does the news get upstairs?

C stops printing. Give A, B and D a different first peer to check.
Compare the time to the first miss with the time all three hear about C.
Now leave all four running. Can one pause at the front desk fool all three neighbors?

Drive SWIM §3.1 probes and §4 gossip. Try each policy in Lifeguard
§IV separately on the same links and clock. One tick is one virtual
millisecond. The host picks the sample and breaks ties. `measure.py`
checks each event.
-/

open QuorumKit.SWIM QuorumKit.SWIM.Lifeguard

private def nodes : List Node := [0, 1, 2, 3]
private def printer : Node := 2

private inductive Policy where
  | basic
  | pace
  | confirm
  | buddy
  deriving DecidableEq

private structure Schedule where
  name : String
  offsets : List Nat
  policy : Policy

private def Schedule.relay (s : Schedule) : Bool :=
  s.name == "relay" || s.name == "silent"

private def Schedule.stopped (s : Schedule) (node : Node) : Bool :=
  node == printer && (s.relay || s.name == "crash" || s.name == "quiet")

private def Schedule.awake (s : Schedule) (node : Node) (now : Nat) : Bool :=
  let pause := s.name == "pause" || s.name == "crowded"
  !s.stopped node && !(pause && node == 0 && 1 ≤ now && now < 36)

/-- The relay run isolates dissemination. Only A samples C. A report
at either other desk must have arrived on a packet. -/
private def Schedule.sample (s : Schedule) (d : Detector) (now : Nat) : List Node :=
  let node := d.peer.localId
  let order := nodes.filter fun n =>
    n != node && !(s.relay && node != 0 && n == printer)
  let start := s.offsets[node]! + now / d.settings.period

  ((order.rotateLeft start).filter fun n => (d.target n).isSome).take 2

private inductive Payload where
  | swim (bytes : ByteArray) (claims : List Claim)
  | nack (id : Probe)

private structure Flight where
  number : Nat
  sender : Node
  dst : Node
  payload : Payload
  due : Nat

private structure Desk where
  detector : Detector
  pace : Pace := {}
  book : Suspicion := {}

private def Desk.step (desk : Desk) (policy : Policy) (now : Nat) (event : Event)
    (claims : List Claim) : Option (Pace × Suspicion.Effects) := do
  let d := desk.detector
  if policy = .confirm then
    return (desk.pace, ← desk.book.step d now event claims)

  guard claims.isEmpty
  let (pace, out) ← match policy with
    | .pace => desk.pace.step d now event
    | .buddy => (Buddy.step d now event).map (desk.pace, ·)
    | _ => (d.step now event).map (desk.pace, ·)

  return (pace, {
    book := {}, next := out.next, result := out.result, changed := out.changed
    send := out.send.map (·, []) })

private structure Network where
  desks : Array Desk
  packets : Array Flight := #[]
  sent : Nat := 0
  trace : Array String := #[]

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

private def Network.log (w : Network) (now node : Nat) (line : String) : Network :=
  { w with trace := w.trace.push s!"{now} {node} {line}" }

private def hex (bytes : ByteArray) : String :=
  bytes.foldl (fun s b => (s.push (b.toNat / 16).digitChar).push (b.toNat % 16).digitChar) ""

/-- Helper notices take the same route and have the same delivery cost as pings. -/
private def Network.send (w : Network) (s : Schedule) (now node dst : Nat) (payload : Payload)
    (label : String) : Network :=
  let drop := s.stopped dst || (s.name == "cut" && node == printer && dst == 0)
  let action := if drop then "drop" else "send"
  let line := s!"{action} {w.sent} {dst} {label}"

  let flight := { number := w.sent, sender := node, dst, payload, due := now + 1 : Flight }
  let packets := if drop then w.packets else w.packets.push flight

  { w.log now node line with packets, sent := w.sent + 1 }

private def Network.datagram (w : Network) (s : Schedule) (now node : Nat) (data : Datagram)
    (claims : List Claim) : Except String Network := do
  if s.policy = .confirm then
    let some desk := w.desks[node]? | throw "Missing sender"
    unless Suspicion.valid desk.detector data.reports claims do
      throw s!"Missing or invalid origin on packet {w.sent}"

  let some bytes := Wire.encode node data | throw s!"Cannot encode packet {w.sent}"
  let head := message data.packet.message
  let news := data.reports.foldl (fun acc r => acc ++ " " ++ report r) head
  let line := claims.foldl (fun acc c => acc ++ s!" from:{c.source}") news

  return w.send s now node data.packet.to (.swim bytes claims) s!"{line} {hex bytes}"

private def Network.step (w : Network) (s : Schedule) (now node : Nat) (event : Event)
    (label : String) (claims : List Claim := []) : Except String Network := do
  let some desk := w.desks[node]? | throw "Missing desk"
  let some (after, out) := desk.step s.policy now event claims | throw s!"Refused {now} {node} {label}"

  let desks := w.desks.set! node ⟨out.next, after, out.book⟩
  let mut next := { w.log now node label with desks }

  if s.policy = .pace then
    if let .probe .. := event then
      let some a := out.next.peer.pending | throw "Missing attempt"
      next := next.log now node s!"pace {desk.pace.score.val} {a.askAt} {after.nextProbe}"

  if let some r := out.result then
    let outcome := match r.outcome with
      | .missed => "miss"
      | .answered none => "direct"
      | .answered (some helper) => s!"via:{helper}"
    next := next.log r.observedAt node
      s!"result {r.probe.sequence} {r.probe.subject} {r.started} {r.deadline} {outcome}"

  if desk.detector.owner != out.next.owner then
    next := next.log now node s!"refute {report out.next.owner.report}"

  for row in out.changed do
    if let some a := out.fired.find? (·.subject == row.report.subject) then
      next := next.log now node s!"alarm {a.subject} {a.incarnation} {a.due}"
    next := next.log row.observedAt row.observer s!"see {report row.report}"

  if s.policy = .confirm then
    for a in out.next.alarms do
      if a ∉ desk.detector.alarms then
        next := next.log now node s!"watch {a.subject} {a.incarnation} {a.due}"

  out.send.foldlM (fun acc (data, origins) => acc.datagram s now node data origins) next

/-- A wakes up with its original timer. Never start a backlog of
probes for the periods it missed. -/
private def timers (w : Network) (s : Schedule) (now : Nat) : Except String Network := do
  let mut next := w
  for desk in w.desks do
    let d := desk.detector
    let node := d.peer.localId
    unless s.awake node now do continue

    if let some t := d.peer.timer then
      if t.due ≤ now then
        next ← next.step s now node (.timeout t) s!"timeout {t.probe.sequence} {t.due}"

    -- A local miss can shorten an alarm and fire it on this tick.
    let some current := next.desks[node]? | throw "Missing desk"
    for a in current.detector.alarms do
      if a.due ≤ now then
        next ← next.step s now node (.expire a) s!"alarm {a.subject} {a.incarnation} {a.due}"

    if s.policy = .pace then
      let some current := next.desks[node]? | throw "Missing helper"
      let (pace, due) := current.pace.tick now
      next := { next with desks := next.desks.set! node { current with pace } }

      for id in due do
        next := next.send s now node id.observer (.nack id) s!"nack {probeId id}"
  return next

private def deliver (w : Network) (s : Schedule) (now : Nat) : Except String Network := do
  -- Keep packets queued during a pause ahead of replies sent this tick.
  let (ready, waiting) := w.packets.partition fun p => p.due ≤ now && s.awake p.dst now
  let mut next := { w with packets := waiting }

  for p in ready do
    let label := s!"receive {p.number}"

    match p.payload with
    | .swim bytes claims =>
      let some data := Wire.decode p.sender bytes | throw s!"Cannot decode packet {p.number}"
      next ← next.step s now p.dst (.receive p.sender data) label claims
    | .nack id =>
      let some desk := next.desks[p.dst]? | throw "Missing observer"
      let pace := desk.pace.nack desk.detector now p.sender id
      let desks := next.desks.set! p.dst { desk with pace }
      next := { next.log now p.dst label with desks }
  return next

private def probes (w : Network) (s : Schedule) (now : Nat) : Except String Network := do
  let mut next := w
  for desk in w.desks do
    let d := desk.detector
    let node := d.peer.localId

    unless s.awake node now && now % d.settings.period == 0 && desk.pace.nextProbe ≤ now do continue
    let subject :: helpers := s.sample d now | continue

    let label := String.intercalate " " ((subject :: helpers).map toString)
    next ← next.step s now node (.probe subject helpers) s!"probe {label}"
  return next

private def run (s : Schedule) : Except String (Array String) := do
  let room := match s.name with
    | "quiet" | "silent" => 0
    | "crowded" => 1
    | _ => 2

  let settings : Settings := { wait := 3, period := 10, grace := 20, copies := 3, room }

  let desks ← nodes.mapM fun node => do
    let reports := (nodes.erase node).map fun n => (Owner.join n).report
    let some d := Detector.start settings node 1 0 reports | throw "Bad starting reports"
    pure ({ detector := d } : Desk)

  let mut w : Network := { desks := desks.toArray }
  for now in [:121] do
    w ← timers w s now
    w ← deliver w s now
    if now < 120 then w ← probes w s now

  unless w.packets.isEmpty && w.desks.all (fun desk => desk.detector.peer.timer.isNone &&
      desk.detector.alarms.isEmpty && desk.pace.reminders.isEmpty && desk.pace.waiting.isEmpty) do
    throw "Packets or timers left at 120 ms"
  return w.trace

def main : IO Unit := do
  let input ← (← IO.getStdin).readToEnd
  for line in input.splitOn "\n" do
    if line.isEmpty then continue

    let ["swim2", trial, a, b, c, d] := line.splitOn " " | throw (IO.userError "Expected swim2")
    let (name, policy) ← match trial.splitOn "+" with
      | [name] => pure (name, Policy.basic)
      | [name, "pace"] => pure (name, Policy.pace)
      | [name, "confirm"] => pure (name, Policy.confirm)
      | [name, "buddy"] => pure (name, Policy.buddy)
      | _ => throw (IO.userError "Unknown policy")

    unless ["well", "cut", "pause", "crowded", "crash", "quiet", "relay", "silent"].contains name do
      throw (IO.userError "Unknown schedule")

    let offset := fun value => ["0", "1", "2"].idxOf? value
    let some offsets := [a, b, c, d].mapM offset | throw (IO.userError "Bad offset")

    let trace ← IO.ofExcept (run ⟨name, offsets, policy⟩)
    IO.println line
    IO.println (String.intercalate "\n" trace.toList)
