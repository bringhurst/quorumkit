import QuorumKit.SWIM.Detector

/-!
# Did B miss C or just repeat A's report?

A misses C at 10 ms. B sends A's news back at 12 ms. A should still
wait until 50 ms. B's own miss moves the alarm to 38 ms. Count the
observer that missed C once, even if every desk relays its report.

This experiment follows Lifeguard §IV-B. Start with live rows, honest
peers and one monotone clock per desk. The host authenticates senders
and passes the original observers alongside the SWIM1 bytes.
-/

namespace QuorumKit.SWIM.Lifeguard

/-- Keep the origin with the exact report, including C's incarnation. -/
structure Claim where
  report : Report
  source : Node
  deriving DecidableEq, Repr

structure Witness where
  claim : Claim
  sent : Nat := 0
  deriving DecidableEq, Repr

structure Suspicion where
  entries : List Witness := []
  deriving DecidableEq, Repr

namespace Suspicion

/-- In a four-desk shop only two other desks can confirm a miss. Use
K = 2, Min = 20 ms and Max = 40 ms. At one confirmation round
40 - 20 log(2)/log(3) up to the next tick. -/
def delay (sources : Nat) : Nat :=
  if sources ≤ 1 then 40 else if sources = 2 then 28 else 20

def about (book : Suspicion) (r : Report) : List Witness :=
  book.entries.filter (·.claim.report == r)

/-- Keep the first three origins even after the last copy goes out.
A duplicate leaves both the timer and the send count alone. -/
def add (book : Suspicion) (c : Claim) : Suspicion :=
  if c ∈ book.entries.map Witness.claim ∨ 3 ≤ (book.about c.report).length then book
  else ⟨book.entries ++ [{ claim := c }]⟩

/-- Drop the whole set when the row advances. This also keeps a late
miss for C at 7 out of the count for C at 8. -/
def current (book : Suspicion) (d : Detector) : Suspicion :=
  ⟨book.entries.filter fun e => d.rows.any (·.report == e.claim.report)⟩

def retime (book : Suspicion) (row : View) : View :=
  if row.report.state = .suspect then
    { row with grace := delay (book.about row.report).length }
  else row

/-- Fire during this event if the new deadline has already passed. -/
def early (book : Suspicion) (now : Nat) (row : View) : Option Alarm := do
  let next := book.retime row
  let alarm ← next.alarm
  guard (next.grace < row.grace ∧ alarm.due ≤ now)
  return alarm

/-- At most one claim per subject fits in a SWIM1 packet. Give the slot
to the origin with the fewest sends. Break ties in arrival order. -/
def pick (book : Suspicion) (r : Report) : Option Witness :=
  ((book.about r).mergeSort fun a b => a.sent ≤ b.sent).head?

def charge (book : Suspicion) (batch : List Claim) : Suspicion :=
  ⟨book.entries.map fun e => if e.claim ∈ batch then { e with sent := e.sent + 1 } else e⟩

/-- Let SWIM choose between subjects using each candidate's send count. -/
def candidate (book : Suspicion) (item : Gossip.Entry) : Gossip.Entry :=
  match book.pick item.report with
  | some e => { item with sent := e.sent }
  | none => item

/-- Charge every selected origin before packing the next helper's packet. -/
def attach (book : Suspicion) (g : Gossip) (room : Nat) (packet : Packet) :
    Suspicion × Gossip × Datagram × List Claim :=
  let ready := { g with entries := g.entries.map book.candidate }
  let (next, data) := ready.attach room packet
  let batch := data.reports.filterMap fun r => (book.pick r).map Witness.claim

  (book.charge batch, next, data, batch)

def pack (book : Suspicion) (g : Gossip) (room : Nat) :
    List Packet → Suspicion × Gossip × List (Datagram × List Claim)
  | [] => (book, g, [])
  | packet :: rest =>
    let (after, next, data, origins) := book.attach g room packet
    let (last, gossip, more) := after.pack next room rest

    (last, gossip, (data, origins) :: more)

structure Effects where
  book : Suspicion
  next : Detector
  result : Option Observation
  changed : List View
  fired : List Alarm := []
  send : List (Datagram × List Claim) := []

/-- Match every origin to a suspicion in packet order. A relay can name
itself only if it missed the subject too. We rely on honest relays. -/
def valid (d : Detector) (reports : List Report) (claims : List Claim) : Bool :=
  claims.map Claim.report == reports.filter (·.state == .suspect) &&
    claims.all fun c => c.source != c.report.subject &&
      (c.source == d.peer.localId || (d.view c.source).isSome)

/-- A local miss counts even if this desk first heard about C from B. -/
def learn (book : Suspicion) (input : Detector.Input) (claims : List Claim) : Suspicion :=
  let heard := claims.foldl add book

  match input.probe.result with
  | some { probe, outcome := .missed, .. } =>
    heard.add ⟨⟨probe.subject, input.sampled, .suspect⟩, probe.observer⟩
  | _ => heard

/-- Run SWIM's checks and row updates first. Choose the reports for
an outgoing ACK after processing any shortened alarms. -/
def step (book : Suspicion) (d : Detector) (now : Nat) (event : Event)
    (claims : List Claim := []) : Option Effects := do
  let input ← d.prepare now event
  guard (valid d input.reports claims)

  let out := d.finish now { input with probe := { input.probe with send := [] } }
  let learned := (book.learn input claims).current out.next
  let fired := out.next.rows.filterMap (learned.early now)

  let mut next := { out.next with rows := out.next.rows.map learned.retime }
  let mut changed := out.changed.map learned.retime

  for alarm in fired do
    let expired ← next.step now (.expire alarm)
    next := expired.next
    changed := changed ++ expired.changed

  let current := learned.current next
  let (after, gossip, send) := current.pack next.gossip d.settings.room input.probe.send

  return { book := after, next := { next with gossip }, result := out.result, changed, fired, send }

end Suspicion
end QuorumKit.SWIM.Lifeguard
