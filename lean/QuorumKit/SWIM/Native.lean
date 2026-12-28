import QuorumKit.SWIM.Wire

/-!
# Can A send a ping if it can't set the timer?

A has nine ticks left on its clock. Its direct timer needs three ticks.
Its last timer needs ten. Check both times before handing the host a
packet. A refusal leaves the host with its previous detector and timers.

The host owns the clock, samples and routes. It authenticates each hop
and caps the input arrays before copying them. Keep SWIM §§3.1 and 4 in
`Detector.step`. Give the host all the effects of one step together.
-/

namespace QuorumKit.SWIM.Native

inductive Failure where
  | invalid
  | exhausted

/-- Hold packet bytes and all the fields the host needs until the next
successful call. The detector itself stays in Lean. -/
structure Frame where
  next : Detector
  send : Array (UInt64 × ByteArray)
  schedule : Array (Array UInt64)
  changed : Array (Array UInt64)
  outcome : Array UInt64

def words (values : List Nat) : Option (Array UInt64) := do
  guard (values.all fun n => n < 2^64)
  return (values.map UInt64.ofNat).toArray

def packet (sender : Node) (d : Datagram) : Option (UInt64 × ByteArray) := do
  let bytes ← Wire.encode sender d
  return (d.packet.to.toUInt64, bytes)

def probeTimer (t : Timer) : List Nat :=
  let kind := if t.phase = .direct then 0 else 1
  [kind, t.probe.observer, t.probe.subject, t.probe.boot, t.probe.sequence, 0, t.due]

def suspicion (a : Alarm) : List Nat :=
  [2, a.observer, a.subject, 0, 0, a.incarnation, a.due]

/-- Return the whole set after each step. A queued token from an older
set still goes through the phase, probe and incarnation checks. -/
def schedule (d : Detector) : List (List Nat) :=
  d.peer.timer.toList.map probeTimer ++ d.alarms.map suspicion

def readTimer : List Nat → Option Event
  | [0, observer, subject, boot, seq, 0, due] =>
    some (.timeout ⟨⟨observer, boot, seq, subject⟩, .direct, due⟩)
  | [1, observer, subject, boot, seq, 0, due] =>
    some (.timeout ⟨⟨observer, boot, seq, subject⟩, .indirect, due⟩)
  | [2, observer, subject, 0, 0, incarnation, due] =>
    some (.expire ⟨observer, subject, incarnation, due⟩)
  | _ => none

def observation (v : View) : List Nat :=
  [v.observer, v.report.subject, v.report.incarnation, v.report.state.rank, v.observedAt]

/-- A late miss and a timely ACK both name the incarnation A sampled.
An ACK can bring a newer incarnation in the same step. -/
def outcome (sampled : Nat) : Option Observation → List Nat
  | none => []
  | some r =>
    let (kind, via) := match r.outcome with
      | .missed => (0, 0)
      | .answered none => (1, 0)
      | .answered (some helper) => (2, helper)

    [kind, r.probe.observer, r.probe.subject, r.probe.boot, r.probe.sequence,
      sampled, r.started, r.deadline, r.observedAt, via]

def frame (out : Detector.Result) : Option Frame := do
  let d := out.next
  guard (d.owner.incarnation < 2^64)
  guard (d.peer.pending.all fun a => a.deadline < 2^64)

  let send ← out.send.mapM (packet d.peer.localId)
  let timers ← (schedule d).mapM words
  let changes ← (out.changed.map observation).mapM words
  let result ← words (outcome d.sampled out.result)

  return ⟨d, send.toArray, timers.toArray, changes.toArray, result⟩

def finish : Option Detector.Result → Except Failure Frame
  | none => .error .invalid
  | some out =>
    match frame out with
    | some f => .ok f
    | none => .error .exhausted

def step (f : Frame) (now : UInt64) (input : Option Event) : Except Failure Frame :=
  finish (input.bind (f.next.step now.toNat))

@[export quorumkit_lean_swim_report]
def report (subject incarnation state : UInt64) : Option Report := do
  let health ← Health.ofRank state.toNat

  return ⟨subject.toNat, incarnation.toNat, health⟩

/-- Pass every initial row to the host, including any suspicion already
in progress. The new observer starts its own grace period now. -/
@[export quorumkit_lean_swim_open]
def openPeer (node boot now wait period grace copies room : UInt64)
    (others : Array (Option Report)) : Except Failure Frame :=
  finish do
    guard (room ≤ 64)
    let initial ← others.toList.mapM id
    let settings : Settings := ⟨wait.toNat, period.toNat, grace.toNat, copies.toNat, room.toNat⟩
    let d ← Detector.start settings node.toNat boot.toNat now.toNat initial

    return { next := d, send := [], result := none, changed := d.rows }

@[export quorumkit_lean_swim_probe]
def probe (f : Frame) (now subject : UInt64) (helpers : Array UInt64) : Except Failure Frame :=
  step f now (some (.probe subject.toNat (helpers.toList.map UInt64.toNat)))

@[export quorumkit_lean_swim_receive]
def receive (f : Frame) (now sender : UInt64) (bytes : ByteArray) : Except Failure Frame :=
  step f now ((Wire.decode sender.toNat bytes).map (.receive sender.toNat))

@[export quorumkit_lean_swim_timeout]
def timeout (f : Frame) (now : UInt64) (token : Array UInt64) : Except Failure Frame :=
  step f now (readTimer (token.toList.map UInt64.toNat))

@[export quorumkit_lean_swim_notice]
def notice (f : Frame) (now subject incarnation state : UInt64) : Except Failure Frame :=
  step f now ((report subject incarnation state).map Event.notice)

@[export quorumkit_lean_swim_status]
def status : Except Failure Frame → UInt8
  | .ok _ => 0
  | .error .invalid => 1
  | .error .exhausted => 2

@[export quorumkit_lean_swim_incarnation]
def incarnation (f : Frame) : UInt64 := f.next.owner.incarnation.toUInt64

@[export quorumkit_lean_swim_packets]
def packets (f : Frame) : Array (UInt64 × ByteArray) := f.send

@[export quorumkit_lean_swim_timers]
def timers (f : Frame) : Array (Array UInt64) := f.schedule

@[export quorumkit_lean_swim_changes]
def changes (f : Frame) : Array (Array UInt64) := f.changed

@[export quorumkit_lean_swim_result]
def result (f : Frame) : Array UInt64 := f.outcome

end QuorumKit.SWIM.Native
