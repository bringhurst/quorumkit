import QuorumKit.SWIM
import QuorumKit.SWIM.History.Detector
import QuorumKit.SWIM.History.Exchange
import QuorumKit.SWIM.History.Gossip
import QuorumKit.SWIM.History.Lifeguard.Buddy
import QuorumKit.SWIM.History.Lifeguard.Probe
import QuorumKit.SWIM.History.Lifeguard.Suspicion
import QuorumKit.SWIM.History.Native
import QuorumKit.SWIM.History.Reports
import QuorumKit.SWIM.History.Wire

/-!
# Which timer can report a miss?

A finishes one probe and starts another for the same printer. A timeout
from the first can still be in the host queue. Follow the local sequence
through every event. Only a new probe can advance it. A restart needs
a fresh boot number from the host.
-/

namespace QuorumKit.SWIM.History

section
variable {p : Peer} {a : Attempt} {now : Nat} {token : Timer} {result : Observation}

/-- A timeout needs the exact timer and a clock at or past its due time. -/
theorem stale_timeout (old : p.timer ≠ some token ∨ now < token.due) :
    p.timeout now token = { next := p } := by
  cases active : p.pending with
  | none => simp [Peer.timeout, active]
  | some a =>
    have skip : token ≠ a.timer ∨ now < token.due := by
      simpa [Peer.timer, active, eq_comm] using old
    simp [Peer.timeout, active, skip]

/-- Asking for help changes the timer once. Even a duplicate of the
first timeout has to pass the phase check. -/
theorem ask (active : p.pending = some a) (direct : a.phase = .direct)
    (due : a.askAt ≤ now) (left : now < a.deadline) :
    let step := p.timeout now a.timer
    step.send = a.helpers.map (fun h => ⟨h, .request a.probe⟩) ∧
    step.result = none ∧ step.next.timer = some ⟨a.probe, .indirect, a.deadline⟩ ∧
    step.next.timeout now a.timer = { next := step.next } := by
  simp [Peer.timeout, Peer.timer, active, Attempt.timer, direct,
    Nat.not_lt_of_ge due, Nat.not_le_of_lt left]

/-- The observation records the original deadline even when the host
runs a direct timer after the whole period has passed. -/
theorem missed (done : (p.timeout now token).result = some result) :
    ∃ a, p.pending = some a ∧ token = a.timer ∧ token.due ≤ now ∧ a.deadline ≤ now ∧
      result = ⟨a.probe, a.started, a.deadline, now, .missed⟩ ∧
      (p.timeout now token).next.pending = none := by
  cases active : p.pending with
  | none => simp [Peer.timeout, active] at done
  | some a =>
    by_cases skip : token ≠ a.timer ∨ now < token.due
    · simp [Peer.timeout, active, skip] at done
    by_cases late : a.deadline ≤ now
    · simp [Peer.timeout, Peer.finish, active, skip, late] at done
      simp [Peer.timeout, Peer.finish, active, skip, late, ← done]
      simpa using skip
    · simp [Peer.timeout, active, skip, late] at done

private theorem answer (id : Probe) (via : Option Node)
    (done : (p.answer now id via).result = some result) :
    ∃ a, p.pending = some a ∧ id = a.probe ∧ a.started ≤ now ∧ now < a.deadline ∧
      (∀ h ∈ via, a.phase = .indirect ∧ h ∈ a.helpers) ∧
      result = ⟨id, a.started, a.deadline, now, .answered via⟩ ∧
      (p.answer now id via).next.pending = none := by
  cases active : p.pending with
  | none => simp [Peer.answer, active] at done
  | some a =>
    by_cases skip : id ≠ a.probe ∨ now < a.started ∨ a.deadline ≤ now
    · simp [Peer.answer, active, skip] at done

    simp at skip
    obtain ⟨rfl, start, left⟩ := skip

    cases via <;>
      simp [Peer.answer, Peer.finish, active, Nat.not_lt_of_ge start, Nat.not_le_of_lt left,
        start, left] at done ⊢
    · exact done.symm
    · split at done
      · rename_i allowed
        obtain ⟨phase, helper⟩ := allowed
        simp [phase, helper]
        exact (Option.some.inj done).symm
      · contradiction

/-- The host authenticates the immediate sender. A relayed answer
also relies on an honest helper. A direct answer can still win the race. -/
theorem answered {sender : Node} {message : Message}
    (done : (p.receive now sender message).result = some result) :
    ∃ a via, p.pending = some a ∧ a.started ≤ now ∧ now < a.deadline ∧
      result = ⟨a.probe, a.started, a.deadline, now, .answered via⟩ ∧
      (p.receive now sender message).next.pending = none ∧
      ((message = .ack a.probe ∧ sender = a.probe.subject ∧ via = none) ∨
       (message = .forwarded a.probe ∧ a.phase = .indirect ∧ sender ∈ a.helpers ∧
        via = some sender)) := by
  by_cases self : sender = p.localId
  · simp [Peer.receive, self] at done
  cases message with
  | ping id | request id =>
    simp [Peer.receive, self] at done
    split at done <;> contradiction
  | ack id =>
    simp only [Peer.receive, ite_eq_right self] at done ⊢
    split at done
    · contradiction
    rename_i valid
    split at done
    · rename_i localAck
      obtain ⟨a, active, rfl, start, left, _, rfl, finished⟩ := answer id none done
      simp at valid
      obtain ⟨rfl, _⟩ := valid
      simp [Ne.symm self, localAck, active, start, left, finished]
    · contradiction
  | forwarded id =>
    simp only [Peer.receive, ite_eq_right self] at done ⊢
    split at done
    · rename_i localAck
      obtain ⟨a, active, rfl, start, left, asked, rfl, finished⟩ := answer id (some sender) done
      simp [localAck, active, start, left, finished, asked sender rfl]
    · contradiction

end

/-- Start between probes. The host may replay packets and timers in any order. -/
inductive Run (start : Peer) : Peer → Prop where
  | idle (empty : start.pending = none) : Run start start
  | probe {p now subject helpers wait period step} (run : Run start p)
      (sent : p.probe now subject helpers wait period = some step) : Run start step.next
  | timeout {p} (run : Run start p) (now : Nat) (token : Timer) :
      Run start (p.timeout now token).next
  | receive {p} (run : Run start p) (now : Nat) (sender : Node) (message : Message) :
      Run start (p.receive now sender message).next

variable {start p : Peer} {a : Attempt} {now : Nat} {token : Timer}

private structure Fresh (start p : Peer) : Prop where
  observer : p.localId = start.localId
  boot : p.boot = start.boot
  sequence : start.sequence ≤ p.sequence
  active : ∀ a, p.pending = some a → start.sequence < p.sequence ∧
    a.probe = ⟨start.localId, start.boot, p.sequence, a.probe.subject⟩

private theorem Fresh.clear (ok : Fresh start p) : Fresh start { p with pending := none } :=
  ⟨ok.observer, ok.boot, ok.sequence, by simp⟩

private theorem Fresh.answer (ok : Fresh start p) (id : Probe) (via : Option Node) :
    Fresh start (p.answer now id via).next := by
  unfold Peer.answer
  repeat' split
  all_goals first | exact ok | exact ok.clear

-- Only probe allocates a sequence number. The indirect phase keeps it.
private theorem Run.fresh (run : Run start p) : Fresh start p := by
  induction run with
  | idle empty => exact ⟨rfl, rfl, Nat.le_refl _, by simp [empty]⟩
  | probe prior sent ok =>
    simp [Peer.probe, guard, Option.bind_eq_some_iff] at sent
    obtain ⟨_, _, rfl⟩ := sent
    exact ⟨ok.observer, ok.boot, Nat.le.step ok.sequence,
      by simp [ok.observer, ok.boot, Nat.lt_succ_of_le ok.sequence]⟩
  | timeout prior now token ok =>
    unfold Peer.timeout
    split
    · exact ok
    · rename_i a active
      split
      · exact ok
      · split
        · exact ok.clear
        · refine ⟨ok.observer, ok.boot, ok.sequence, ?_⟩
          intro b same
          cases Option.some.inj same
          exact ok.active a active
  | receive prior now sender message ok =>
    cases message <;> simp only [Peer.receive]
    repeat' split
    all_goals first | exact ok | exact ok.answer _ _

/-- Every later timer belongs to this boot and names a new attempt. -/
theorem Run.current (run : Run start p) (active : p.pending = some a) :
    start.sequence < p.sequence ∧
    a.probe = ⟨start.localId, start.boot, p.sequence, a.probe.subject⟩ :=
  run.fresh.active a active

/-- A reply to a finished probe cannot match any later attempt, even
when the observer picks the same subject and helpers. -/
theorem Run.new_probe (run : Run start p) (active : p.pending = some a) {id : Probe}
    (old : id.boot ≠ start.boot ∨ id.sequence ≤ start.sequence) : a.probe ≠ id := by
  obtain ⟨later, current⟩ := run.current active
  rw [current]
  rintro rfl
  simp [Nat.not_le_of_gt later] at old

/-- Even a timer that is now overdue cannot fire against a later probe. -/
theorem Run.old_timer (run : Run start p)
    (old : token.probe.boot ≠ start.boot ∨ token.probe.sequence ≤ start.sequence) :
    p.timeout now token = { next := p } := by
  apply stale_timeout
  left
  intro same
  obtain ⟨a, pending, rfl⟩ := Option.map_eq_some_iff.mp same
  exact run.new_probe pending old rfl

/-- Neither the direct reply nor a helper's copy can end a later probe. -/
theorem Run.old_reply (run : Run start p) (sender : Node) {id : Probe}
    (old : id.boot ≠ start.boot ∨ id.sequence ≤ start.sequence) :
    (p.receive now sender (.ack id)).result = none ∧
    (p.receive now sender (.forwarded id)).result = none := by
  constructor <;> apply Option.eq_none_iff_forall_ne_some.mpr
  all_goals
    intro result done
    obtain ⟨a, _, active, _, _, _, _, route⟩ := answered done
    have different := run.new_probe active old
    simp [Ne.symm different] at route

/-- Gossip never starts or finishes a probe on its own. Project the
observer's session onto the same probe, reply and timer steps. -/
theorem Session.probes {first d : Detector} {sent : List Report}
    (run : Session first d sent) (idle : first.peer.pending = none) :
    Run first.peer d.peer := by
  induction run with
  | begin => exact .idle idle
  | @step d _ now event _ prior accepted ih =>
    obtain ⟨input, prepared, rfl⟩ := Option.map_eq_some_iff.mp accepted
    change Run first.peer input.probe.next
    cases event <;> simp [Detector.prepare, guard, Option.bind_eq_some_iff] at prepared
    · obtain ⟨_, _, _, _, _, sent, rfl⟩ := prepared
      exact .probe ih sent
    · obtain ⟨_, _, rfl⟩ := prepared
      exact .receive ih _ _ _
    · obtain ⟨_, rfl⟩ := prepared
      exact .timeout ih _ _
    · obtain ⟨_, rfl⟩ := prepared
      exact ih
    · obtain ⟨_, _, rfl⟩ := prepared
      exact ih

end QuorumKit.SWIM.History
