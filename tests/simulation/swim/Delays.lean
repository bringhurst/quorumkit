import SwimDesk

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

open QuorumKit.SWIM SwimDesk

private def nodes : List Node := [0, 1, 2, 3]
private def printer : Node := 2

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

private structure Flight where
  number : Nat
  sender : Node
  packet : Outgoing
  due : Nat

private structure Network where
  desks : Array Desk
  packets : Array Flight := #[]
  sent : Nat := 0
  trace : Array String := #[]

/-- Charge dropped packets a send number too. A later delivery must
still identify the original send when we replay the trace. -/
private def Network.apply (w : Network) (s : Schedule) (now node : Nat) (out : SwimDesk.Step) : Network := Id.run do
  let mut next := { w with desks := w.desks.set! node out.next, trace := w.trace ++ out.lines }
  for packet in out.send do
    let drop := s.stopped packet.dst || (s.name == "cut" && node == printer && packet.dst == 0)
    let action := if drop then "drop" else "send"
    let line := s!"{now} {node} {action} {next.sent} {packet.dst} {packet.label}"
    let flight : Flight := ⟨next.sent, node, packet, now + 1⟩
    let packets := if drop then next.packets else next.packets.push flight

    next := { next with packets, sent := next.sent + 1, trace := next.trace.push line }
  return next

/-- A wakes up with its original timer. Never start a backlog of
probes for the periods it missed. -/
private def timers (w : Network) (s : Schedule) (now : Nat) : Except String Network := do
  let mut next := w
  for desk in w.desks do
    let node := desk.detector.peer.localId
    unless s.awake node now do continue

    if let some t := desk.detector.peer.timer then
      if t.due ≤ now then
        next := next.apply s now node (← desk.timeout now t)

    -- A local miss can shorten an alarm and fire it on this tick.
    let some current := next.desks[node]? | throw "Missing desk"
    for a in current.detector.alarms do
      if a.due ≤ now then
        let some active := next.desks[node]? | throw "Missing alarm owner"
        next := next.apply s now node (← active.expire now a)

    if s.policy = .pace then
      let some current := next.desks[node]? | throw "Missing helper"
      next := next.apply s now node (current.remind now)
  return next

private def deliver (w : Network) (s : Schedule) (now : Nat) : Except String Network := do
  -- Keep packets queued during a pause ahead of replies sent this tick.
  let (ready, waiting) := w.packets.partition fun p => p.due ≤ now && s.awake p.packet.dst now
  let mut next := { w with packets := waiting }

  for p in ready do
    let some desk := next.desks[p.packet.dst]? | throw "Missing observer"
    let out ← desk.receive now p.number p.sender p.packet.payload
    next := next.apply s now p.packet.dst out
  return next

private def probes (w : Network) (s : Schedule) (now : Nat) : Except String Network := do
  let mut next := w
  for desk in w.desks do
    let d := desk.detector
    let node := d.peer.localId
    unless s.awake node now && now % d.settings.period == 0 && desk.pace.nextProbe ≤ now do continue

    next := next.apply s now node (← desk.probe now (s.sample d now))
  return next

private def run (s : Schedule) : Except String (Array String) := do
  let room := match s.name with
    | "quiet" | "silent" => 0
    | "crowded" => 1
    | _ => 2

  let desks ← nodes.mapM fun node => start node room s.policy
  let mut w : Network := { desks := desks.toArray }
  for now in [:121] do
    w ← timers w s now
    w ← deliver w s now
    if now < 120 then w ← probes w s now

  unless w.packets.isEmpty && w.desks.all Desk.idle do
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
