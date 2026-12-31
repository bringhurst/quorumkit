import QuorumKit.HistoryChecks.Repair
import QuorumKit.Specification.Replicas

/-!
# What backs the surviving directory at unlink?

First count distinct disks and hosts. Then trace each report back to an
inventory row after the last directory change and the last outage of its
host. A report used for retirement cannot also justify deletion.
-/

namespace QuorumKit.HistoryChecks.Repair

variable {s t : State} {line revision readers repairs : Nat} {target : Disk}
  {events : List Event}

/-- Every remaining disk has to answer under the current revision. -/
def State.readable (s : State) (disk : Disk) (bytes : List Nat) : Prop :=
  disk.host ∉ s.offline ∧ Report.mk s.revision disk bytes ∈ s.reports

theorem covered_iff {keep : List Disk} : s.covered keep ↔
    Specification.Replicas s.required keep Disk.id Disk.host (State.readable s) s.bytes := by
  simp only [State.covered, Bool.and_eq_true, decide_eq_true_eq, List.all_eq_true,
    State.verified]
  constructor
  · rintro ⟨⟨count, ids, hosts⟩, saved⟩
    exact ⟨count, ids, hosts, saved⟩
  · intro ok
    exact ⟨⟨ok.count, ok.disks, ok.hosts⟩, ok.intact⟩

/-- Only a directory change or an outage of this particular host
invalidates the report. An `up` row cannot bring it back. -/
def Keeps (report : Report) : Event → Prop
  | .publish .. | .retire .. => False
  | .down host => report.disk.host ≠ host
  | _ => True

def Current (events : List Event) (report : Report) : Prop :=
  ∃ before after, events = before ++ .inventory report :: after ∧ ∀ e ∈ after, Keeps report e

private theorem origin {report : Report} {event : Event}
    (found : report ∈ event.reportsAfter s.reports) :
    event = .inventory report ∨ (report ∈ s.reports ∧ Keeps report event) := by
  -- The two directory changes leave an empty inbox. On an outage,
  -- membership in the filtered list gives the surviving host inequality.
  cases event <;> simp [Event.reportsAfter, Keeps] at found ⊢ <;> try exact found
  exact found.imp_left Eq.symm

private theorem extend {before : List Event} {event : Event}
    (prior : ∀ r ∈ s.reports, Current before r) (step : s.step event = .ok t) :
    ∀ r ∈ t.reports, Current (before ++ [event]) r := by
  unfold State.step at step
  cases choice : s.decision event with
  | error =>
    rw [choice] at step
    cases step
  | ok next =>
    rw [choice] at step
    cases step
    intro r found
    rcases origin (s := s) (event := event) found with same | ⟨old, kept⟩
    · -- The new inventory row itself is the witness.
      exact ⟨before, [], by simp [same], by simp⟩
    · -- An earlier witness survives one more event on its right.
      obtain ⟨first, rest, rfl, valid⟩ := prior r old
      refine ⟨first, rest ++ [event], by simp, ?_⟩
      intro other member
      rcases List.mem_append.mp member with earlier | last
      · exact valid _ earlier
      · exact List.mem_singleton.mp last ▸ kept

/-- Move the cut after each accepted row. A prefix can include any
number of outages before the host sends the report we need. -/
theorem replay_reports {before : List Event} (ok : replay s line events = .ok t)
    (prior : ∀ r ∈ s.reports, Current before r) :
    ∀ r ∈ t.reports, Current (before ++ events) r := by
  induction events generalizing before s line with
  | nil =>
    simp [replay] at ok
    simpa [← ok] using prior
  | cons event rest ih =>
    rw [replay] at ok
    cases step : s.step event with
    | error => simp [step] at ok
    | ok next =>
      rw [step] at ok
      simpa using ih (before := before ++ [event]) (s := next) (line := line + 1) ok (extend prior step)

private theorem locations {event : Event} (step : s.step event = .ok t) :
    t.locations = event.locationsAfter s.locations := by
  unfold State.step at step
  cases choice : s.decision event <;> rw [choice] at step <;> cases step
  rfl

/-- An outage discards the reading. The identity of the disk survives
both outages and directory changes, including retirement. -/
theorem remembered {disk : Disk} (known : disk ∈ s.locations) (run : replay s line events = .ok t) :
    disk ∈ t.locations := by
  induction events generalizing s line with
  | nil =>
    simp [replay] at run
    exact run ▸ known
  | cons event rest ih =>
    rw [replay] at run
    cases step : s.step event with
    | error => simp [step] at run
    | ok next =>
      rw [step] at run
      apply ih (s := next) (line := line + 1) _ run
      rw [locations step]
      cases event <;> simp [Event.locationsAfter, known]

/-- A fresh report on a new host needs a fresh disk ID. The first
observation can be a founding member or an inventory of a spare. -/
theorem same_host {first : Event} {disk : Disk} {report : Report} {after last : State}
    (start : s.step first = .ok after) (seen : disk ∈ first.locationsAfter [])
    (run : replay after line events = .ok t) (read : t.step (.inventory report) = .ok last)
    (id : disk.id = report.disk.id) : disk.host = report.disk.host := by
  have known : disk ∈ after.locations := by
    rw [locations start]
    cases first <;> simp [Event.locationsAfter] at seen ⊢ <;> simp [seen]
  have member := remembered known run

  -- The original disk still participates in the host check, even if
  -- every report in the old round has gone away.
  have mismatch (different : disk.host ≠ report.disk.host) :
      (t.copies ++ t.locations).any (fun d => d.id == report.disk.id && d.host != report.disk.host) = true := by
    exact List.any_eq_true.mpr ⟨disk, List.mem_append_right _ member, by simp [id, different]⟩
  apply Classical.byContradiction
  intro different
  simp only [State.step, State.decision, mismatch different, ↓reduceIte, Id.run] at read
  repeat' first | contradiction | split at read

/-- A slice may start after retirement. Either the target and revision
were already fixed there, or we need a retirement row in this slice. -/
private def Origin (s t : State) (events : List Event) : Prop :=
  t.required = s.required ∧ t.bytes = s.bytes ∧
    ∀ disk, t.phase = .retired disk →
      (s.phase = .retired disk ∧ s.revision = t.revision) ∨
      ∃ rev, .retire rev disk ∈ events ∧ t.revision = rev + 1

private theorem one {event : Event} (step : s.step event = .ok t) : Origin s t [event] := by
  unfold State.step at step
  cases choice : s.decision event with
  | error =>
    rw [choice] at step
    cases step
  | ok next =>
    rw [choice] at step
    cases step

    -- Updating the inbox changes none of these fields. Split the guards
    -- on the decision itself. Only retirement sets the target, and that
    -- branch advances the revision by one.
    change Origin s next [event]
    cases event <;> simp [State.decision, Id.run, pure, State.publish, State.retire, State.delete] at choice
    all_goals
      repeat' first | contradiction | split at choice
      cases choice
      simp [Origin]

private theorem original (run : replay s line events = .ok t) : Origin s t events := by
  induction events generalizing s line with
  | nil =>
    simp [replay] at run
    simp [Origin, run]
  | cons event rest ih =>
    rw [replay] at run
    cases step : s.step event with
    | error => simp [step] at run
    | ok next =>
      rw [step] at run
      obtain ⟨count, bytes, first⟩ := one step
      obtain ⟨later, same, last⟩ := ih (s := next) (line := line + 1) run
      refine ⟨later.trans count, same.trans bytes, fun disk retired => ?_⟩

      -- If the suffix inherited this retirement, look one row further
      -- back. Otherwise its witness already belongs to the whole trace.
      rcases last disk retired with ⟨held, rev⟩ | ⟨n, found, eq⟩
      · rcases first disk held with ⟨prior, previous⟩ | ⟨n, found, eq⟩
        · exact .inl ⟨prior, previous.trans rev⟩
        · have head := List.mem_singleton.mp found
          exact .inr ⟨n, List.mem_cons.mpr (.inl head), rev.symm.trans eq⟩
      · exact .inr ⟨n, List.mem_cons_of_mem _ found, eq⟩

/-- Check the target and the *current* readers and repairs at unlink.
The starting inbox is empty, so every survivor's evidence comes from
this recording. A host still has to authenticate the rows and hold the
disks steady through the unlink. -/
theorem deletion {u : State} (initial : s.phase = .initial) (empty : s.reports = [])
    (run : replay s line events = .ok t) (ok : t.step (.delete revision target readers repairs) = .ok u) :
    (∃ rev, .retire rev target ∈ events ∧ revision = rev + 1) ∧
    target.id ∉ t.copies.map Disk.id ∧ target.host ∉ t.offline ∧ readers = 0 ∧ repairs = 0 ∧
    Specification.Replicas s.required t.copies Disk.id Disk.host
      (fun disk bytes => disk.host ∉ t.offline ∧ Current events ⟨revision, disk, bytes⟩) s.bytes := by
  -- A successful delete passed the directory, pin and coverage guards.
  have checked : ∃ next, t.delete revision target readers repairs = .ok next := by
    simp [State.step, State.decision] at ok
    split at ok <;> try contradiction
    split at ok <;> try contradiction
    cases result : t.delete revision target readers repairs with
    | ok next => exact ⟨next, rfl⟩
    | error =>
      rw [result] at ok
      cases ok
  obtain ⟨next, decision⟩ := checked
  unfold State.delete at decision
  split at decision <;> try contradiction
  split at decision <;> try contradiction
  split at decision <;> try contradiction
  rename_i identity pins covered
  simp only [not_or, Decidable.not_not, Bool.not_eq_true', Bool.not_eq_false] at identity pins covered
  obtain ⟨retired, rfl, gone, live⟩ := identity
  obtain ⟨count, ids, hosts, saved⟩ := covered_iff.mp covered

  -- The starting phase rules out an inherited retirement. Use the
  -- original count and seal when checking the final placement.
  obtain ⟨factor, bytes, source⟩ := original run
  have witnessed := (source target retired).resolve_left (by simp [initial])
  rw [← factor, ← bytes]
  refine ⟨witnessed, gone, live, pins.1, pins.2, count, ids, hosts, fun disk member => ?_⟩
  obtain ⟨online, inventory⟩ := saved disk member
  have observed := replay_reports (before := []) run (by simp [empty]) _ inventory
  exact ⟨online, by simpa using observed⟩

end QuorumKit.HistoryChecks.Repair
