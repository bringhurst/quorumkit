import QuorumKit.SegmentedLog.History.Snapshot
import QuorumKit.SegmentedLog.Publication

/-!
# Can a power cut during publication undo a stop?

First show that truncation never passes the last slot in the new image.
Then split a committed run at the new snapshot. Both images lead to the
same final state by replay. Only the new one can lose log entries. Its
replay already skips every slot that truncation could have removed.
-/

namespace QuorumKit.SegmentedLog.Snapshot

variable {target old : Image} {s t : Install} {action : Action} {actions : List Action}

private def Stage.safe (image : Image) : Stage → Prop
  | .durable through => through ≤ image.manifest.applied
  | _ => True

private theorem advanced {a b : Stage} (step : a.advance target action = some b) :
    b.safe target := by
  -- The first directory sync creates a durable name for the payload.
  -- Only the second starts truncation, with zero slots removed.
  cases a <;> cases action <;> simp [Stage.advance, guard, Option.bind_eq_some_iff] at step
  all_goals
    first | subst b | obtain ⟨_, rfl⟩ := step
    simp [Stage.safe] <;> omega

private theorem Install.safe_step (safe : s.stage.safe target) (step : s.step target action = some t) :
    t.stage.safe target := by
  simp [Install.step, guard, Option.bind_eq_some_iff] at step
  obtain ⟨_, step⟩ := step
  split at step
  · cases step
    split
    · trivial
    · exact safe
  · simp [Option.bind_eq_some_iff] at step
    obtain ⟨stage, move, rfl⟩ := step
    exact advanced move

private theorem Install.safe_run (safe : s.stage.safe target)
    (run : actions.foldlM (Install.step target) s = some t) : t.stage.safe target := by
  induction actions generalizing s with
  | nil =>
    have same : s = t := by simpa using run
    exact same ▸ safe
  | cons action actions ih =>
    simp [List.foldlM_cons, Option.bind_eq_some_iff] at run
    obtain ⟨next, step, rest⟩ := run
    exact ih (safe_step safe step) rest

/-- Truncation may stop part way through the old log. Replay skips the
rest of that prefix. At the first slot past the cut both scans stop. -/
private theorem skipped (log : List Command) {through applied : Nat} (le : through ≤ applied) :
    (log.dropWhile fun c => decide (c.slot ≤ through)).dropWhile (fun c => decide (c.slot ≤ applied)) =
      log.dropWhile (fun c => decide (c.slot ≤ applied)) := by
  induction log with
  | nil => rfl
  | cons cmd rest ih =>
    by_cases gone : cmd.slot ≤ through
    · simp [gone, Nat.le_trans gone le, ih]
    · simp [gone]

variable {initial cut last : State} {before after : List Command}

theorem Run.append (first : Run initial before cut) (second : Run cut after last) :
    Run initial (before ++ after) last := by
  induction first with
  | done => exact second
  | step chosen _ ih => exact .step chosen (ih second)

/-- The old log may begin before the old snapshot. Each newly applied
command advances one slot. A trim still names the same log origin. -/
theorem Run.slots (run : Run initial before cut) :
    initial.applied ≤ cut.applied ∧ initial.book.first.lineage = cut.book.first.lineage ∧
    ∀ cmd ∈ before, cmd.slot ≤ cut.applied := by
  induction run with
  | done => simp
  | step chosen _ ih =>
    obtain ⟨le, origin, covered⟩ := ih
    refine ⟨?_, ?_, ?_⟩
    · cases chosen <;> simp only at le <;> omega
    · refine Eq.trans ?_ origin
      cases chosen with
      | append _ save => rw [(History.committed_frame save).same]
      | stop => rfl
      | roll _ link => rw [(History.roll_fences link).1]
      | expire trim => exact (History.expire_prefix trim).2.1.symm
    · intro cmd member
      rcases List.mem_cons.mp member with rfl | later
      · cases chosen <;> exact le
      · exact covered cmd later

/-- A crash during any accepted sequence of writes, syncs, replacement,
errors and truncations recovers exactly the committed state. In particular
the new process sees the same fence and the same saved results. -/
theorem Run.published (first : Run initial before cut) (second : Run cut after last)
    (original : capture initial = some old) (saved : capture cut = some target)
    {prior : List Command} (past : ∀ cmd ∈ prior, cmd.slot ≤ initial.applied)
    (run : actions.foldlM (Install.step target) {} = some t) (switched : Bool) :
    t.restart initial.book.first.lineage last.applied old target (prior ++ before ++ after) switched =
      some last := by
  have safe := Install.safe_run (s := {}) (by trivial) run
  have fromOld := (first.append second).reopened original past
  rw [← List.append_assoc] at fromOld

  -- The new image covers the old commands and the whole run to the cut.
  obtain ⟨le, origin, covered⟩ := first.slots
  have fromNew := second.reopened saved (old := prior ++ before) (by
    intro cmd member
    rcases List.mem_append.mp member with earlier | recent
    · exact Nat.le_trans (past _ earlier) le
    · exact covered _ recent)
  rw [← origin] at fromNew

  unfold Install.restart Install.crash
  cases stage : t.stage with
  | renamed => cases switched <;> assumption
  | durable through =>
    rw [stage] at safe
    have included : through ≤ cut.applied := by
      simp [capture, guard, Option.bind_eq_some_iff] at saved
      obtain ⟨_, _, _, rfl⟩ := saved
      exact safe
    -- Decode the same manifest on both sides before comparing the logs.
    simpa [reopen, restored saved, skipped _ included] using fromNew
  | _ => exact fromOld

end QuorumKit.SegmentedLog.Snapshot
