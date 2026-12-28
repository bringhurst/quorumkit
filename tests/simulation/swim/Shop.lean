import QuorumKit.SWIM

/-!
# How fast does the news get upstairs?

C stops printing. Give A, B and D a different first peer to check.
Compare the time to the first miss with the time all three hear about C.
Then pause A in a healthy shop. Expect some bad news about a live peer.

Drive the same SWIM §3.1 probes and §4 gossip in every run. One tick
is one virtual millisecond. The host picks the sample and breaks ties.
`measure.py` checks the trace and counts observations at each desk.
-/

open QuorumKit.SWIM

private def nodes : List Node := [0, 1, 2, 3]
private def printer : Node := 2

private structure Schedule where
  name : String
  offsets : List Nat

private def Schedule.relay (s : Schedule) : Bool :=
  s.name == "relay" || s.name == "silent"

private def Schedule.stopped (s : Schedule) (node : Node) : Bool :=
  node == printer && (s.relay || s.name == "crash" || s.name == "quiet")

private def Schedule.awake (s : Schedule) (node : Node) (now : Nat) : Bool :=
  !s.stopped node && !(s.name == "pause" && node == 0 && 1 ≤ now && now < 36)

/-- The relay run isolates dissemination. Only A samples C. A report
at either other desk must have arrived on a packet. -/
private def Schedule.sample (s : Schedule) (d : Detector) (now : Nat) : List Node :=
  let node := d.peer.localId
  let order := nodes.filter fun n =>
    n != node && !(s.relay && node != 0 && n == printer)
  let start := s.offsets[node]! + now / d.settings.period

  ((order.rotateLeft start).filter fun n => (d.target n).isSome).take 2

private structure Flight where
  number : Nat
  sender : Node
  dst : Node
  bytes : ByteArray
  due : Nat

private structure Shop where
  desks : Array Detector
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

private def message (m : Message) : String :=
  let (kind, id) := match m with
    | .ping id => ("ping", id)
    | .request id => ("request", id)
    | .ack id => ("ack", id)
    | .forwarded id => ("forwarded", id)
  s!"{kind} {id.observer}:{id.boot}:{id.sequence}:{id.subject}"

private def Shop.log (w : Shop) (now node : Nat) (line : String) : Shop :=
  { w with trace := w.trace.push s!"{now} {node} {line}" }

private def hex (bytes : ByteArray) : String :=
  bytes.foldl (fun s b => (s.push (b.toNat / 16).digitChar).push (b.toNat % 16).digitChar) ""

private def Shop.send (w : Shop) (s : Schedule) (now node : Nat) (data : Datagram) :
    Except String Shop := do
  let some bytes := Wire.encode node data | throw s!"Cannot encode packet {w.sent}"
  let dst := data.packet.to
  let drop := s.stopped dst || (s.name == "cut" && node == printer && dst == 0)
  let action := if drop then "drop" else "send"
  let head := s!"{action} {w.sent} {dst} {message data.packet.message}"
  let line := data.reports.foldl (fun acc r => acc ++ " " ++ report r) head

  let flight := { number := w.sent, sender := node, dst, bytes, due := now + 1 : Flight }
  let packets := if drop then w.packets else w.packets.push flight
  return { w.log now node s!"{line} {hex bytes}" with packets, sent := w.sent + 1 }

private def Shop.step (w : Shop) (s : Schedule) (now node : Nat) (event : Event)
    (label : String) : Except String Shop := do
  let some d := w.desks[node]? | throw "Missing desk"
  let some out := d.step now event | throw s!"Refused {now} {node} {label}"
  let mut next := { w.log now node label with desks := w.desks.set! node out.next }

  if let some r := out.result then
    let outcome := match r.outcome with
      | .missed => "miss"
      | .answered none => "direct"
      | .answered (some helper) => s!"via:{helper}"
    next := next.log r.observedAt node
      s!"result {r.probe.sequence} {r.probe.subject} {r.started} {r.deadline} {outcome}"

  if d.owner != out.next.owner then
    next := next.log now node s!"refute {report out.next.owner.report}"

  for row in out.changed do
    next := next.log row.observedAt row.observer s!"see {report row.report}"

  out.send.foldlM (fun acc data => acc.send s now node data) next

/-- A wakes up with its original timer. Never start a backlog of
probes for the periods it missed. -/
private def timers (w : Shop) (s : Schedule) (now : Nat) : Except String Shop := do
  let mut next := w
  for d in w.desks do
    let node := d.peer.localId
    unless s.awake node now do continue

    if let some t := d.peer.timer then
      if t.due ≤ now then
        next ← next.step s now node (.timeout t) s!"timeout {t.probe.sequence} {t.due}"

    for a in d.alarms do
      if a.due ≤ now then
        next ← next.step s now node (.expire a) s!"alarm {a.subject} {a.incarnation} {a.due}"
  return next

private def deliver (w : Shop) (s : Schedule) (now : Nat) : Except String Shop := do
  -- Keep packets queued during a pause ahead of replies sent this tick.
  let (ready, waiting) := w.packets.partition fun p => p.due ≤ now && s.awake p.dst now
  let mut next := { w with packets := waiting }

  for p in ready do
    let some data := Wire.decode p.sender p.bytes | throw s!"Cannot decode packet {p.number}"
    next ← next.step s now p.dst (.receive p.sender data) s!"receive {p.number}"
  return next

private def probes (w : Shop) (s : Schedule) (now : Nat) : Except String Shop := do
  let mut next := w
  for d in w.desks do
    let node := d.peer.localId
    unless s.awake node now && now % d.settings.period == 0 do continue
    let subject :: helpers := s.sample d now | continue

    let label := String.intercalate " " ((subject :: helpers).map toString)
    next ← next.step s now node (.probe subject helpers) s!"probe {label}"
  return next

private def run (s : Schedule) : Except String (Array String) := do
  let settings : Settings := {
    wait := 3, period := 10, grace := 20, copies := 3
    room := if s.name == "quiet" || s.name == "silent" then 0 else 2 }

  let desks ← nodes.mapM fun node => do
    let reports := (nodes.erase node).map fun n => (Owner.join n).report
    let some d := Detector.start settings node 1 0 reports | throw "Bad starting reports"
    pure d

  let mut w : Shop := { desks := desks.toArray }
  for now in [:121] do
    w ← timers w s now
    w ← deliver w s now
    if now < 120 then w ← probes w s now

  unless w.packets.isEmpty && w.desks.all (fun d => d.peer.timer.isNone && d.alarms.isEmpty) do
    throw "Packets or timers left at 120 ms"
  return w.trace

def main : IO Unit := do
  let input ← (← IO.getStdin).readToEnd
  for line in input.splitOn "\n" do
    if line.isEmpty then continue
    let ["swim2", name, a, b, c, d] := line.splitOn " " | throw (IO.userError "Expected swim2")
    unless ["well", "cut", "pause", "crash", "quiet", "relay", "silent"].contains name do
      throw (IO.userError "Unknown schedule")

    let offset := fun value => ["0", "1", "2"].idxOf? value
    let some offsets := [a, b, c, d].mapM offset | throw (IO.userError "Bad offset")

    let trace ← IO.ofExcept (run ⟨name, offsets⟩)
    IO.println line
    IO.println (String.intercalate "\n" trace.toList)
