/-!
# Did the printer answer this probe?

A pings C and hears nothing. A asks B to try C. The next reply could
come straight from C, through B, or from yesterday's shift. Match the
whole probe and check the return path before stopping the timer.

See Das, Gupta and Motivala, SWIM (DSN 2002), §3.1 and Figure 1. Use
one local monotone clock. The host picks the sample, authenticates
each sender and maps node IDs to routes. It gives a restarting observer
a fresh boot number before sending any packet.
-/

namespace QuorumKit.SWIM

abbrev Node := Nat

structure Probe where
  observer : Node
  boot : Nat
  sequence : Nat
  subject : Node
  deriving DecidableEq, Repr

inductive Message where
  | ping (probe : Probe)
  | request (probe : Probe)
  | ack (probe : Probe)
  | forwarded (probe : Probe)
  deriving DecidableEq, Repr

def Message.probeId : Message → Probe
  | .ping id | .request id | .ack id | .forwarded id => id

structure Packet where
  to : Node
  message : Message
  deriving DecidableEq, Repr

inductive Phase where
  | direct
  | indirect
  deriving DecidableEq, Repr

/-- Keep the phase in the timer. A queued direct timeout can arrive
again after A has asked B for help. -/
structure Timer where
  probe : Probe
  phase : Phase
  due : Nat
  deriving DecidableEq, Repr

structure Attempt where
  probe : Probe
  helpers : List Node
  started : Nat
  askAt : Nat
  deadline : Nat
  phase : Phase := .direct
  deriving DecidableEq, Repr

def Attempt.timer (a : Attempt) : Timer :=
  ⟨a.probe, a.phase, if a.phase = .direct then a.askAt else a.deadline⟩

inductive Outcome where
  | answered (via : Option Node)
  | missed
  deriving DecidableEq, Repr

/-- A miss says how long the observer waited. The host can also see
how late it ran the timer. Suspicion and gossip follow separately. -/
structure Observation where
  probe : Probe
  started : Nat
  deadline : Nat
  observedAt : Nat
  outcome : Outcome
  deriving DecidableEq, Repr

structure Peer where
  localId : Node
  boot : Nat
  sequence : Nat := 0
  pending : Option Attempt := none
  deriving DecidableEq, Repr

structure Step where
  next : Peer
  send : List Packet := []
  result : Option Observation := none
  deriving DecidableEq, Repr

namespace Peer

/-- After each step, replace the host timer if this value changed. -/
def timer (peer : Peer) : Option Timer := peer.pending.map Attempt.timer

/-- Freeze the sample at the start of the period. Leave time for the
first round trip and two more through a helper. -/
def probe (peer : Peer) (now : Nat) (subject : Node) (helpers : List Node)
    (wait period : Nat) : Option Step := do
  guard (peer.pending = none ∧ 0 < wait ∧ 3 * wait ≤ period)
  guard (peer.localId :: subject :: helpers).Nodup

  let id : Probe := ⟨peer.localId, peer.boot, peer.sequence + 1, subject⟩
  let attempt : Attempt := {
    probe := id, helpers, started := now, askAt := now + wait, deadline := now + period }
  let next := { peer with sequence := id.sequence, pending := some attempt }

  return { next, send := [⟨subject, .ping id⟩] }

def finish (peer : Peer) (a : Attempt) (now : Nat) (outcome : Outcome) : Step :=
  { next := { peer with pending := none }
    result := some ⟨a.probe, a.started, a.deadline, now, outcome⟩ }

/-- An observer that slept through the period reports one miss. It
has no time left to send indirect pings. -/
def timeout (peer : Peer) (now : Nat) (token : Timer) : Step :=
  let idle : Step := { next := peer }

  match peer.pending with
  | none => idle
  | some a =>
    if token ≠ a.timer ∨ now < token.due then idle
    else if a.deadline ≤ now then peer.finish a now .missed
    else
      let next := { peer with pending := some { a with phase := .indirect } }
      { next, send := a.helpers.map fun helper => ⟨helper, .request a.probe⟩ }

/-- C can answer directly during either phase. A counts a report from
B only after asking B. At the deadline, the timeout wins either order. -/
def answer (peer : Peer) (now : Nat) (id : Probe) (via : Option Node) : Step :=
  let idle : Step := { next := peer }

  match peer.pending with
  | none => idle
  | some a =>
    if id ≠ a.probe ∨ now < a.started ∨ a.deadline ≤ now then idle
    else if via.all (fun helper => a.phase == .indirect && a.helpers.contains helper) then
      peer.finish a now (.answered via)
    else idle

/-- An honest helper relays C's ack to the observer named on the ping.
It needs no queue of other peers' probes. Relaying a packet leaves its
own probe and timer alone. -/
def receive (peer : Peer) (now : Nat) (sender : Node) (message : Message) : Step :=
  let idle : Step := { next := peer }
  let send (to : Node) (body : Message) : Step := { next := peer, send := [⟨to, body⟩] }

  if sender = peer.localId then idle else
  match message with
  | .ping id =>
    if id.subject = peer.localId ∧ id.observer ≠ peer.localId then send sender (.ack id)
    else idle
  | .request id =>
    if sender = id.observer ∧ peer.localId ≠ id.subject ∧ sender ≠ id.subject then
      send id.subject (.ping id)
    else idle
  | .ack id =>
    if sender ≠ id.subject ∨ id.observer = id.subject then idle
    else if id.observer = peer.localId then peer.answer now id none
    else send id.observer (.forwarded id)
  | .forwarded id =>
    if id.observer = peer.localId then peer.answer now id (some sender)
    else idle

end Peer
end QuorumKit.SWIM
