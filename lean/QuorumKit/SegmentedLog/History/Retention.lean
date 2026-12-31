import QuorumKit.SegmentedLog.History.Inventory
import QuorumKit.SegmentedLog.Retention

/-!
# Can a delayed deletion race a new reader or a repair?

Follow one pin across every other open and close. At deletion, check
that the pin list is empty, the target still names this disk and one
of two durable decisions permits the deletion.
-/

namespace QuorumKit.SegmentedLog.History
open Retention

variable {Value : Type} [DecidableEq Value] {segment first : Segment} {file after : File Value}
  {archive : Archive segment Value} {target : Target} {reports : List (Inventory Value)}
  {purpose : Use} {token : Pin}

/-- Comparing the log ID alone would allow an old generation to open
or delete a copy at the same offset. Check both assignments first. -/
theorem assignment (ok : sameLog first segment) :
    first.valid ∧ segment.valid ∧ first.lineage = segment.lineage ∧
    first.generation = segment.generation ∧ (first.number = segment.number → first = segment) := by
  simp only [sameLog, Bool.and_eq_true, decide_eq_true_eq] at ok
  exact ⟨ok.1.1, ok.1.2, ok.2⟩

theorem pin_assignment (step : file.pin first archive purpose = some (after, token)) :
    sameLog first segment := by
  simp [File.pin, available, guard, Option.bind_eq_some_iff] at step
  exact step.1.1

theorem pinned (step : file.pin first archive purpose = some (after, token)) :
    first.lineage = segment.lineage ∧ first.number ≤ segment.number ∧
    archive.fetch file.image = some archive.records ∧ token ∈ after.pins ∧
    token = ⟨segment, file.image.copy, file.incarnation, file.next, purpose⟩ ∧ after.next = file.next + 1 := by
  have origin := (assignment (pin_assignment step)).2.2.1
  simp [File.pin, available, guard, Option.bind_eq_some_iff] at step
  obtain ⟨⟨_, live, _⟩, intact, rfl, rfl⟩ := step
  obtain ⟨data, read⟩ := Option.ne_none_iff_exists.mp intact
  rw [(fetched read.symm).2] at read
  exact ⟨origin, live, read.symm, List.mem_cons_self, rfl, rfl⟩

/-- Include delayed and repeated closes. Only a process restart can
reset the serial number on this disk. -/
inductive Session : File Value → Prop where
  | start {file : File Value} (empty : file.pins = []) : Session file
  | openFile {file next : File Value} {token : Pin} {first segment : Segment}
      {archive : Archive segment Value} {purpose : Use} (prior : Session file)
      (step : file.pin first archive purpose = some (next, token)) : Session next
  | close {file : File Value} (prior : Session file) (token : Pin) : Session (file.release token)
  | restart {file : File Value} (prior : Session file) : Session file.restart

/-- Each new token has a larger serial than every open handle. A restart
removes all old handles before the serial can return to zero. -/
theorem Session.current (session : Session file) :
    file.pins.Nodup ∧ ∀ p ∈ file.pins, p.incarnation = file.incarnation ∧ p.serial < file.next := by
  induction session with
  | start empty => simp [empty]
  | restart => simp [File.restart]
  | @openFile before next pin _ _ _ _ _ step prior =>
    simp [File.pin, guard, Option.bind_eq_some_iff] at step
    obtain ⟨_, _, rfl, rfl⟩ := step
    refine ⟨List.nodup_cons.mpr ⟨?_, prior.1⟩, ?_⟩
    · -- A reused token would have to precede its own serial number.
      intro reused
      exact Nat.lt_irrefl _ (prior.2 _ reused).2
    · intro p present
      rcases List.mem_cons.mp present with rfl | earlier
      · exact ⟨rfl, Nat.lt_succ_self _⟩
      · obtain ⟨same, less⟩ := prior.2 _ earlier
        exact ⟨same, Nat.lt_succ_of_lt less⟩
  | close _ token prior =>
    exact ⟨prior.1.erase token, fun p held => prior.2 p (List.mem_of_mem_erase held)⟩

/-- A late close cannot release a new handle at the same serial number. -/
theorem Session.stale_close (session : Session file) (old : token.incarnation < file.incarnation) :
    file.release token = file := by
  have absent : token ∉ file.pins := by
    intro held
    exact (Nat.ne_of_lt old) (session.current.2 token held).1
  simp [File.release, List.erase_of_not_mem absent]

/-- Other clients can open or close the same copy while this token is
live. A delayed close for an older serial number also belongs here. -/
inductive Holding (token : Pin) : File Value → Prop where
  | start {file : File Value} (held : token ∈ file.pins) : Holding token file
  | openFile {file next : File Value} {other : Pin} {first segment : Segment}
      {archive : Archive segment Value} {purpose : Use} (prior : Holding token file)
      (step : file.pin first archive purpose = some (next, other)) : Holding token next
  | close {file : File Value} (prior : Holding token file) (other : Pin) (different : token ≠ other) :
      Holding token (file.release other)

theorem Holding.present (run : Holding token file) : token ∈ file.pins := by
  induction run with
  | start held => exact held
  | openFile _ step ih =>
    simp [File.pin, guard, Option.bind_eq_some_iff] at step
    obtain ⟨_, _, rfl, _⟩ := step
    exact List.mem_cons_of_mem _ ih
  | close _ _ different ih => exact (List.mem_erase_of_ne different).mpr ih

theorem delete_assignment (ok : file.canErase target first archive reports) :
    sameLog first segment := by
  simp only [File.canErase, Bool.and_eq_true] at ok
  exact ok.1.2

/-- Apply the archive's replica-count proof only when the segment is
live. For an expired copy, the end offset must also be out of reach. -/
theorem delete_safe (ok : file.canErase target first archive reports) :
    target.segment = segment ∧ target.copy = file.image.copy ∧ target.revision = archive.revision ∧
    file.image.segment = segment ∧ file.image.revision = archive.revision ∧
    file.pins = [] ∧ first.lineage = segment.lineage ∧
    ((segment.number < first.number ∧ segment.start + archive.records.length ≤ first.start) ∨
      (target.copy ∉ archive.copies ∧ segment.copies.length ≤ archive.copies.length ∧ archive.copies.Nodup ∧
        ∀ other ∈ archive.copies, Inventory.mk segment archive.revision other archive.records ∈ reports)) := by
  have origin := (assignment (delete_assignment ok)).2.2.1
  simp only [File.canErase, File.matchesTarget, Bool.and_eq_true, decide_eq_true_eq,
    List.isEmpty_iff] at ok
  obtain ⟨⟨⟨⟨identity, copy, revision, image, current⟩, idle⟩, _⟩, permission⟩ := ok
  refine ⟨identity, copy, revision, image, current, idle, origin, ?_⟩
  split at permission
  · rename_i past
    exact .inl ⟨past, of_decide_eq_true permission⟩
  · obtain ⟨_, _, _, _, outside, enough, distinct, intact⟩ := erase_safe permission
    exact .inr ⟨outside, enough, distinct, intact⟩

/-- Advancing the log start leaves open files pinned until close. -/
theorem Holding.protected (run : Holding token file) :
    file.canErase target first archive reports = false := by
  cases decision : file.canErase target first archive reports with
  | false => rfl
  | true =>
    have empty := (delete_safe decision).2.2.2.2.2.1
    have present := run.present
    simp [empty] at present

end QuorumKit.SegmentedLog.History
