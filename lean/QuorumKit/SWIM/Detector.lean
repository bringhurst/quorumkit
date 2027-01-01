import QuorumKit.SWIM.Gossip

/-!
# Can A miss a probe and still learn that C is alive?

A probes C at incarnation 7. A delayed ACK from an earlier probe
brings C's refutation at 8. The ACK cannot finish this probe. If A
times out, the miss for 7 cannot start a suspicion about 8.

Combine SWIM §§3.1, 4.1 and 4.2. The host authenticates honest peers,
checks the starting reports and chooses the samples. Each detector
uses one local monotone clock and a fixed list of node IDs.
-/

namespace QuorumKit.SWIM

structure Settings where
  wait : Nat
  period : Nat
  grace : Nat
  copies : Nat
  room : Nat
  deriving DecidableEq, Repr

inductive Event where
  | probe (subject : Node) (helpers : List Node)
  | receive (sender : Node) (data : Datagram)
  | timeout (token : Timer)
  | expire (token : Alarm)
  | notice (news : Report)
  deriving DecidableEq, Repr

structure Detector where
  settings : Settings
  clock : Nat
  peer : Peer
  sampled : Nat := 0
  owner : Owner
  rows : List View
  gossip : Gossip
  deriving DecidableEq, Repr

namespace Detector

/-- Install the host's starting view. A new node advertises its own arrival.
Remote reports may already include suspicions and departures. -/
def start (settings : Settings) (node boot now : Nat) (others : List Report) : Option Detector := do
  guard (0 < settings.wait ∧ 3 * settings.wait ≤ settings.period ∧ 0 < settings.grace)
  guard (others.map Report.subject).Nodup

  let rows ← others.mapM (View.watch node now settings.grace)
  let owner := Owner.join node
  let gossip : Gossip := { copies := settings.copies }

  return {
    settings, clock := now, peer := { localId := node, boot }, owner, rows
    gossip := gossip.record owner.report }

def view (d : Detector) (node : Node) : Option View :=
  d.rows.find? fun row => row.report.subject == node

/-- Replace the host's timers with `peer.timer` and these alarms. -/
def alarms (d : Detector) : List Alarm := d.rows.filterMap View.alarm

/-- The host can sample live and suspected peers for either role. -/
def target (d : Detector) (node : Node) : Option View := do
  let row ← d.view node
  guard (row.report.state = .alive ∨ row.report.state = .suspect)
  return row

private def known (d : Detector) (node : Node) : Bool :=
  node == d.peer.localId || (d.view node).isSome

/-- Check the envelope and every report together. The probe rules
check who can answer. Old replies can still bring fresh news. -/
private def accepts (d : Detector) (sender : Node) (data : Datagram) : Bool :=
  let id := data.packet.message.probeId
  data.packet.to == d.peer.localId && (d.view sender).isSome &&
    d.known id.observer && d.known id.subject && id.observer != id.subject &&
    data.reports.length ≤ d.settings.room &&
    data.reports.all (fun r => d.known r.subject) && (data.reports.map Report.subject).Nodup

/-- Save the incarnation once at probe start. A helper can send its
own traffic through this peer while the probe is in flight. -/
structure Input where
  probe : Step
  sampled : Nat
  reports : List Report := []
  alarm : Option Alarm := none

def prepare (d : Detector) (now : Nat) (event : Event) : Option Input := do
  guard (d.clock ≤ now)
  let idle : Input := { probe := { next := d.peer }, sampled := d.sampled }

  match event with
  | .probe subject helpers =>
    let row ← d.target subject
    guard (helpers.all fun h => (d.target h).isSome)
    let step ← d.peer.probe now subject helpers d.settings.wait d.settings.period
    return { probe := step, sampled := row.report.incarnation }
  | .receive sender data =>
    guard (d.accepts sender data)
    let step := d.peer.receive now sender data.packet.message
    return { idle with probe := step, reports := data.reports }
  | .timeout token => return { idle with probe := d.peer.timeout now token }
  | .expire token => return { idle with alarm := some token }
  | .notice news =>
    guard (d.view news.subject).isSome
    return { idle with reports := [news] }

def Input.update (input : Input) (now : Nat) (row : View) : View :=
  let heard := input.reports.foldl (fun v r => v.merge now r) row
  let checked := match input.probe.result with
    | none => heard
    | some result => heard.observe input.sampled result

  match input.alarm with
  | none => checked
  | some token => checked.expire now token

/-- Return every row in roster order and the changes in that same order.
Two reports can compete for the last space in a packet. -/
def Input.refresh (input : Input) (now : Nat) (rows : List View) : List View × List View :=
  let next := rows.map (input.update now)
  let changed := (rows.zip next).filterMap fun (before, after) =>
    if before.report = after.report then none else some after
  (next, changed)

-- Compare a row while we still have its old report. Building a second
-- list of pairs would allocate one pair per peer on every timer tick.
private def scan (input : Input) (now : Nat) (rows changed : List View) :
    List View → List View × List View
  | [] => (rows.reverse, changed.reverse)
  | before :: rest =>
    let after := input.update now before
    let changes := if before.report = after.report then changed else after :: changed
    scan input now (after :: rows) changes rest

private def refreshRows (input : Input) (now : Nat) (rows : List View) :=
  scan input now [] [] rows

/-- Compile the two passes as one. Both accumulators hold the prefix
already visited in reverse order. Only a changed report enters both. -/
@[csimp] private theorem refresh_eq : Input.refresh = refreshRows := by
  funext input now rows
  have loop (rest seen changes : List View) :
      scan input now seen changes rest =
        (seen.reverse ++ (input.refresh now rest).1, changes.reverse ++ (input.refresh now rest).2) := by
    induction rest generalizing seen changes with
    | nil => simp [scan, Input.refresh]
    | cons row rest ih =>
      -- The head of the zip pairs this row with its own update. The
      -- suffix starts at the next row in both lists.
      rw [scan, ih]
      by_cases same : row.report = (input.update now row).report <;>
        simp [Input.refresh, same]

  simpa [refreshRows] using (loop rows [] []).symm

/-- Each helper gets its own packet. Charge the reports on the first
packet before deciding what fits on the second. -/
def pack (room : Nat) (g : Gossip) : List Packet → Gossip × List Datagram
  | [] => (g, [])
  | packet :: rest =>
    let (after, data) := g.attach room packet
    let (next, more) := pack room after rest
    (next, data :: more)

structure Result where
  next : Detector
  send : List Datagram
  result : Option Observation
  changed : List View
  deriving DecidableEq, Repr

/-- Process gossip before packing a reply. C can put its refutation
on the very ACK it sends back to B. -/
def finish (d : Detector) (now : Nat) (input : Input) : Result :=
  let owner := input.reports.foldl Owner.refute d.owner
  let (rows, changed) := input.refresh now d.rows

  let gossip := if owner = d.owner then d.gossip else d.gossip.record owner.report
  let ready := changed.foldl (fun g row => g.record row.report) gossip
  let (gossip, send) := pack d.settings.room ready input.probe.send

  let next := { d with
    clock := now, peer := input.probe.next, sampled := input.sampled, owner, rows, gossip }

  { next, send, result := input.probe.result, changed }

/-- On refusal keep `d`. A valid event can change a row even if no
probe finished. -/
def step (d : Detector) (now : Nat) (event : Event) : Option Result :=
  (d.prepare now event).map (d.finish now)

end Detector
end QuorumKit.SWIM
