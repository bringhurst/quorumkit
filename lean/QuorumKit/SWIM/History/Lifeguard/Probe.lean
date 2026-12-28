import QuorumKit.SWIM.Lifeguard.Probe

/-!
# Can B's NACK cost A an answer?

B sends a NACK. Then C answers B. Check that B can still forward the
answer and that A can count it until the deadline it chose at the start.
Only a matching helper can take its name off the waiting list.
-/

namespace QuorumKit.SWIM.History.Lifeguard
open QuorumKit.SWIM.Lifeguard

variable {p next : Pace} {d : Detector} {now : Nat} {out : Detector.Result}

theorem intervals (p : Pace) (base : Settings) (positive : 0 < base.wait)
    (fits : 3 * base.wait ≤ base.period) :
    0 < (p.tune base).wait ∧ 3 * (p.tune base).wait ≤ (p.tune base).period ∧
    (p.tune base).period ≤ base.period * 9 := by
  simp only [Pace.tune, ← Nat.mul_assoc]
  exact ⟨Nat.mul_pos positive (Nat.succ_pos _), Nat.mul_le_mul_right _ fits,
    Nat.mul_le_mul_left _ p.score.isLt⟩

/-- The start event sets the gate and the deadline to the same tick.
The witness is the pending attempt SWIM created from A's sample. -/
theorem started {subject : Node} {helpers : List Node}
    (accepted : p.step d now (.probe subject helpers) = some (next, out)) :
    p.nextProbe ≤ now ∧ out.next.settings = d.settings ∧ next.score = p.score ∧
    next.nextProbe = now + (p.tune d.settings).period ∧
    ∃ a, out.next.peer.pending = some a ∧ a.started = now ∧ a.helpers = helpers ∧
      a.probe = ⟨d.peer.localId, d.peer.boot, d.peer.sequence + 1, subject⟩ ∧
      a.askAt = now + (p.tune d.settings).wait ∧ a.deadline = next.nextProbe ∧
      out.send.map (·.packet) = [⟨subject, .ping a.probe⟩] := by
  simp [Pace.step, guard, Option.bind_eq_some_iff] at accepted
  obtain ⟨ready, result, run, rfl, rfl⟩ := accepted
  obtain ⟨input, prepared, rfl⟩ := Option.map_eq_some_iff.mp run
  simp [Detector.prepare, guard, Option.bind_eq_some_iff] at prepared
  obtain ⟨_, _, _, _, _, sent, rfl⟩ := prepared
  simp [Peer.probe, guard, Option.bind_eq_some_iff] at sent
  obtain ⟨_, _, rfl⟩ := sent

  exact ⟨ready, rfl, rfl, rfl, _, rfl, rfl, rfl, rfl, rfl, rfl, rfl⟩

/-- After the start, ordinary SWIM handles every reply, timeout and report.
This also covers an ACK forwarded after a NACK. -/
theorem ordinary (p : Pace) (d : Detector) (now : Nat) (event : Event)
    (later : ∀ subject helpers, event ≠ .probe subject helpers) :
    (p.step d now event).map Prod.snd = d.step now event := by
  cases run : d.step now event <;> cases event
  all_goals first | exact False.elim (later _ _ rfl) | simp [Pace.step, run]

/-- A timeout can send several requests. Sending the second one must
leave the score and the next start time alone. -/
private theorem sent (p : Pace) (node now wait : Nat) (packets : List Datagram) :
    let after := packets.foldl (fun acc data => acc.sent node now wait data.packet) p
    after.score = p.score ∧ after.nextProbe = p.nextProbe := by
  induction packets generalizing p with
  | nil => exact ⟨rfl, rfl⟩
  | cons data rest ih =>
    obtain ⟨score, gate⟩ := ih (p.sent node now wait data.packet)
    simp only [List.foldl_cons, score, gate]
    unfold Pace.sent
    split <;> try exact ⟨rfl, rfl⟩
    split <;> exact ⟨rfl, rfl⟩

/-- Score the result once. A refutation rides on the same packet as
an answer, so check both effects of the accepted event. -/
theorem scored {event : Event} (later : ∀ subject helpers, event ≠ .probe subject helpers)
    (accepted : p.step d now event = some (next, out)) :
    next.score = (p.feedback out.result (d.owner != out.next.owner)).score ∧
    next.nextProbe = p.nextProbe := by
  have run := ordinary p d now event later
  rw [accepted] at run
  have ok : d.step now event = some out := run.symm

  cases event
  · exact False.elim (later _ _ rfl)
  all_goals
    simp [Pace.step, ok] at accepted
    subst next
    exact sent _ _ _ _ _

/-- Look for the active probe whenever a NACK changes the list. A stale
probe, an unasked helper or an answer at the deadline cannot do that. -/
theorem heard {sender : Node} {id : Probe} (changed : p.nack d now sender id ≠ p) :
    ∃ a, d.peer.pending = some a ∧ a.probe = id ∧ a.phase = .indirect ∧
      sender ∈ a.helpers ∧ d.clock ≤ now ∧ now < a.deadline ∧
      ∀ h, h ∈ (p.nack d now sender id).waiting ↔ h ∈ p.waiting ∧ h ≠ sender := by
  unfold Pace.nack at changed ⊢
  split at changed
  · contradiction
  · rename_i a pending
    split at changed
    · rename_i valid
      obtain ⟨rfl, indirect, asked, current, timely⟩ := valid
      refine ⟨a, pending, rfl, indirect, asked, current, timely, ?_⟩
      simp [indirect, asked, current, timely]
    · contradiction

/-- After a miss, charge the observer for silence from any number of
helpers just once. The new score cannot exceed eight. -/
theorem missed (p : Pace) (obs : Observation) (lost : obs.outcome = .missed) :
    (p.feedback (some obs) false).score.val =
      min 8 (p.score.val + if p.waiting = [] then 1 else 2) ∧
    (p.feedback (some obs) false).waiting = [] := by
  simp [Pace.feedback, lost]

theorem refuted (p : Pace) :
    (p.feedback none true).score.val = min 8 (p.score.val + 1) := by
  rfl

theorem answered (p : Pace) (obs : Observation) {via : Option Node}
    (ok : obs.outcome = .answered via) :
    (p.feedback (some obs) false).score.val = p.score.val - 1 := by
  simp [Pace.feedback, ok]

/-- An ACK removes every reminder for this probe. The helper may owe
other observers a NACK for the same subject. -/
theorem forwarded (p : Pace) (node now wait : Nat) (id : Probe) (r : Reminder) :
    r ∈ (p.sent node now wait ⟨id.observer, .forwarded id⟩).reminders ↔
      r ∈ p.reminders ∧ r.probe ≠ id := by
  simp [Pace.sent]

theorem due (p : Pace) (now : Nat) (id : Probe) :
    id ∈ (p.tick now).2 ↔ ∃ r ∈ p.reminders, r.due ≤ now ∧ r.probe = id := by
  simp [Pace.tick, List.partition_eq_filter_filter, and_assoc]

/-- A second timer at this tick cannot send another NACK. -/
theorem tick_twice (p : Pace) (now : Nat) : ((p.tick now).1.tick now).2 = [] := by
  simp [Pace.tick, List.partition_eq_filter_filter, List.filter_filter]

end QuorumKit.SWIM.History.Lifeguard
