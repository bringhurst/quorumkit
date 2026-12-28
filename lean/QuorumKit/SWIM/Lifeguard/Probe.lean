import QuorumKit.SWIM.Detector

/-!
# How long should A wait after a miss?

A pings C and asks B to try too. B hears nothing. It sends a negative
acknowledgment (NACK) to A. If even that goes missing, A may be slow
reading replies. Give A three times as long on its next probe.

This experiment follows Lifeguard §IV-A and note 5 with S = 8. Use
honest peers, authenticated senders and one monotone clock per desk.
The host delivers NACKs separately from SWIM1 packets. A NACK names
the whole probe. The helper uses its own base wait for its timer.
-/

namespace QuorumKit.SWIM.Lifeguard

structure Reminder where
  probe : Probe
  due : Nat
  deriving DecidableEq, Repr

/-- Keep one pace alongside each detector. `waiting` lists helpers this
observer asked. `reminders` covers requests it took from other observers. -/
structure Pace where
  score : Fin 9 := 0
  nextProbe : Nat := 0
  waiting : List Node := []
  reminders : List Reminder := []
  deriving DecidableEq, Repr

namespace Pace

/-- Sample the multiplier once at probe start. The base settings stay
with the detector, even when two probes in a row miss their deadlines. -/
def tune (p : Pace) (base : Settings) : Settings :=
  let factor := p.score.val + 1

  { base with wait := base.wait * factor, period := base.period * factor }

/-- Charge at most one extra point for missing helpers on a failed probe.
A successful probe earns one point back. Process a refutation on the
same packet after scoring the probe. -/
def feedback (p : Pace) (result : Option Observation) (refuted : Bool) : Pace :=
  let score := match result.map Observation.outcome with
    | none => p.score.val
    | some (.answered _) => p.score.val - 1
    | some .missed => p.score.val + if p.waiting.isEmpty then 1 else 2

  let score := min 8 (score + refuted.toNat)

  { p with score := ⟨score, Nat.lt_succ_of_le (Nat.min_le_left ..)⟩
           waiting := if result.isSome then [] else p.waiting }

/-- Follow the packets SWIM actually sends. An observer that slept through
its deadline never asked for help. It expects no NACKs. -/
def sent (p : Pace) (node now wait : Nat) (packet : Packet) : Pace :=
  match packet.message with
  | .request _ => { p with waiting := packet.to :: p.waiting }
  | .ping id =>
    if id.observer = node ∨ p.reminders.any (·.probe == id) then p
    else
      -- Round 80% of the direct wait up to the next clock tick.
      let due := now + (4 * wait + 4) / 5

      { p with reminders := p.reminders ++ [⟨id, due⟩] }
  | .forwarded id => { p with reminders := p.reminders.filter (·.probe != id) }
  | .ack _ => p

/-- Run due reminders in request order. A later ACK still travels to
its observer along the ordinary SWIM path. -/
def tick (p : Pace) (now : Nat) : Pace × List Probe :=
  let (due, later) := p.reminders.partition (·.due ≤ now)

  ({ p with reminders := later }, due.map Reminder.probe)

/-- A NACK only accounts for the helper. The probe stays open. -/
def nack (p : Pace) (d : Detector) (now : Nat) (sender : Node) (id : Probe) : Pace :=
  match d.peer.pending with
  | none => p
  | some a =>
    if a.probe = id ∧ a.phase = .indirect ∧ sender ∈ a.helpers ∧
        d.clock ≤ now ∧ now < a.deadline then
      { p with waiting := p.waiting.filter (· != sender) }
    else p

/-- Run one detector event. Keep the period chosen at probe start even if
A hears a suspicion about itself before the next probe. -/
def step (p : Pace) (d : Detector) (now : Nat) (event : Event) : Option (Pace × Detector.Result) := do
  match event with
  | .probe subject helpers =>
    guard (p.nextProbe ≤ now)

    let settings := p.tune d.settings
    let out ← ({ d with settings } : Detector).step now (.probe subject helpers)

    let next := { out.next with settings := d.settings }
    return ({ p with nextProbe := now + settings.period, waiting := [] }, { out with next })
  | _ =>
    let out ← d.step now event
    let pace := p.feedback out.result (d.owner != out.next.owner)
    let next := out.send.foldl (fun acc data =>
      acc.sent d.peer.localId now d.settings.wait data.packet) pace

    return (next, out)

end Pace
end QuorumKit.SWIM.Lifeguard
