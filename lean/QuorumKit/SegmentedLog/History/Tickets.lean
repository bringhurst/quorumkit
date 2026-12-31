import QuorumKit.SegmentedLog.History.Callbacks

/-!
# Can a ticket come round again?

Compare incarnations first. A restart may reuse a sequence number.
Within one open, each accepted job advances the sequence. A discarded
callback leaves the ticket unchanged. These facts hold for file writes
and application work as well as the first sync of a command.
-/

namespace QuorumKit.SegmentedLog.Callbacks

/-- Compare two tickets issued by the same worker across any number of
restarts. The host routes callbacks to the right partition first. -/
def Ticket.Before (old current : Ticket) : Prop :=
  old.incarnation < current.incarnation ∨
    (old.incarnation = current.incarnation ∧ old.sequence < current.sequence)

variable {origin : Nat} {w t last : Worker} {input : Input} {inputs : List Input} {events : List Host.Event}

private theorem consumed {result : Completion} (ok : w.finish result = some t) :
    t.ticket = { w.ticket with sequence := w.ticket.sequence + 1 } := by
  cases job : w.job <;> cases result <;> simp [Worker.finish, job, Option.bind_eq_some_iff] at ok
  case save.synced =>
    subst t
    rfl
  case apply.apply =>
    obtain ⟨_, _, _, _, rfl⟩ := ok
    rfl
  case checkpoint.file =>
    obtain ⟨_, _, rfl⟩ := ok
    rfl
  case checkpoint.publish =>
    split at ok <;> try contradiction
    simp [guard, Option.bind_eq_some_iff] at ok
    obtain ⟨_, rfl⟩ := ok
    rfl

/-- Only an ignored notification can leave a ticket in use. Every
observable input advances the job number or starts a new incarnation. -/
theorem advanced (ok : w.step origin input = some t) :
    (observe w.ticket input = [] ∧ t = w) ∨ w.ticket.Before t.ticket := by
  cases input with
  | packet =>
    simp [Worker.step, guard, Option.bind_eq_some_iff] at ok
    obtain ⟨_, rfl⟩ := ok
    exact .inr (.inr ⟨rfl, Nat.lt_succ_self _⟩)
  | snapshot =>
    simp [Worker.step, guard, Option.bind_eq_some_iff] at ok
    obtain ⟨_, _, _, rfl⟩ := ok
    exact .inr (.inr ⟨rfl, Nat.lt_succ_self _⟩)
  | callback id result =>
    by_cases same : id = w.ticket
    · have value := consumed (result := result) (w := w) (t := t) (by simpa [Worker.step, same] using ok)
      rw [value]
      exact .inr (.inr ⟨rfl, Nat.lt_succ_self _⟩)
    · simp [Worker.step, same] at ok
      exact .inl ⟨by simp [observe, same], ok.symm⟩
  | restart =>
    simp [Worker.step, Worker.recover, Option.bind_eq_some_iff] at ok
    obtain ⟨_, _, rfl⟩ := ok
    exact .inr (.inl (Nat.lt_succ_self _))

/-- After a ticket has been consumed, a second completion with that
ticket cannot affect any later job. The payload can be arbitrary. -/
theorem Dispatch.duplicate (used : w.step origin input = some t) (active : observe w.ticket input ≠ [])
    (rest : Dispatch origin t inputs last events) (result : Completion) :
    last.step origin (.callback w.ticket result) = some last := by
  have earlier := (advanced used).resolve_left (fun ignored => active ignored.1)
  clear used
  induction rest with
  | done =>
    rename_i current
    have different : w.ticket ≠ current.ticket := by
      intro equal
      simp [Ticket.Before, equal] at earlier
    simp [Worker.step, different]
  | step _ accepted _ ih =>
    apply ih
    rcases advanced accepted with ⟨_, rfl⟩ | later
    · exact earlier
    · -- Compare sequence numbers only if all three incarnations match.
      unfold Ticket.Before at *
      omega

end QuorumKit.SegmentedLog.Callbacks
