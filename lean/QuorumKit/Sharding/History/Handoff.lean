import QuorumKit.Sharding.Handoff
import QuorumKit.Sharding.History.Transfer

/-!
# What keeps the source quiet after the directory forgets its row?

Show that publication preserves every row outside the edit. For a row
inside the edit, find its stop in that group's log. Stops survive every
later step. This lets us prove ownership over all installed grants,
including those a restarted process can still find on an old disk.
-/

namespace QuorumKit.Sharding.Handoff
open History (active acceptedBy)

variable {size : Nat} {s t : Handoff size} {row : Row size} {event : Event size}
  {book next : Directory size} {operation : Nat} {task : Task size} {command : Command}

private theorem checked_rows {rows : List (Row size)} {table : RangeMap size}
    (checked : RangeMap.check rows = some table) : table.rows = rows := by
  -- Both checks attach proofs to exactly the rows the host proposed.
  unfold RangeMap.check Cache.check at checked
  split at checked <;> simp at checked
  obtain ⟨_, rfl⟩ := checked
  rfl

private theorem outside {edit : Edit size} {before after : RangeMap size}
    (change : edit.install before = some after) (present : row ∈ before.rows)
    (other : row ∉ edit.sources) : row ∈ after.rows := by
  simp [Edit.install, guard] at change
  split at change <;> try contradiction
  -- Sorting the new rows by start key changes only the order.
  rw [checked_rows change, List.mem_mergeSort]
  exact List.mem_append_left _ (List.mem_filter.mpr ⟨present, by simp [other]⟩)

/-- Publication carries a fence from each source. A source that can
still accept calls therefore lies outside this edit. -/
private theorem stays (lookup : book.lookup operation = some task)
    (allowed : s.permitted operation task command) (changed : book.apply operation command = some next)
    (present : row ∈ book.table.rows) (live : s.retired row = false) : row ∈ next.table.rows := by
  cases stage : task.advance (book.version + 1) command with
  | none => simp [Directory.apply, lookup, stage] at changed
  | some result =>
    cases result <;> simp [Directory.apply, lookup, stage, Option.bind_eq_some_iff] at changed
    case published =>
      obtain ⟨_, installed, rfl⟩ := changed
      apply outside installed present
      intro source

      -- The directory accepted the matching commit for this operation.
      -- Its stop list must include this exact assignment, even for a merge.
      rw [(History.published stage).2.2] at allowed
      have all := (Bool.and_eq_true _ _).mp allowed |>.1
      have fence : Fence.mk operation row ∈ s.fences := by
        simpa using List.all_eq_true.mp all row source
      have off : s.retired row := List.any_eq_true.mpr ⟨_, fence, by simp⟩
      simp [live] at off
    all_goals subst next; exact present

/-- A directory edit can change a term and an assignment. A local stop
continues to apply to the old assignment in every later term. -/
structure Durable (s t : Handoff size) : Prop where
  grants : s.installed ⊆ t.installed
  fences : s.fences ⊆ t.fences
  decisions : s.decisions ⊆ t.decisions

/-- A stopped grant can remain on a disk forever. Only live grants
need a matching row in the current directory. -/
def Current (s : Handoff size) : Prop :=
  ∀ row ∈ s.installed, s.retired row = false → row ∈ s.directory.table.rows

theorem Durable.stop (saved : Durable s t) (off : s.retired row) : t.retired row := by
  obtain ⟨fence, present, same⟩ := List.any_eq_true.mp off
  exact List.any_eq_true.mpr ⟨fence, saved.fences present, same⟩

private theorem kept {α : Type} {items : List α} : items ⊆ items := fun _ h => h

private theorem added {α : Type} {item : α} {items : List α} : items ⊆ item :: items :=
  fun _ h => List.mem_cons_of_mem _ h

/-- Only start adds a grant. Only publication can remove its row from
  the directory. Check those two cases against the same invariant. -/
private theorem preserve (saved : s.step event = some t) : Durable s t ∧ (Current s → Current t) := by
  cases event <;> simp [step, guard, Option.bind_eq_some_iff] at saved
  case reserve =>
    obtain ⟨_, reserved, rfl⟩ := saved
    simp [Directory.reserve, guard] at reserved
    split at reserved <;> try contradiction
    split at reserved <;> try contradiction
    cases reserved
    exact ⟨⟨kept, kept, kept⟩, fun before => before⟩
  case decide =>
    obtain ⟨_, _, _, _, rfl⟩ := saved
    exact ⟨⟨kept, kept, added⟩, fun before => before⟩
  case stop =>
    obtain ⟨_, _, _, _, rfl⟩ := saved
    refine ⟨⟨kept, added, kept⟩, fun before r member live => before r member ?_⟩
    -- An open gate after this save lacks both the new stop and any old one.
    exact (Bool.or_eq_false_iff.mp live).2
  case update =>
    obtain ⟨_, lookup, allowed, _, changed, rfl⟩ := saved
    exact ⟨⟨kept, kept, kept⟩, fun before r member live =>
      stays lookup allowed changed (before r member live) live⟩
  case start =>
    obtain ⟨_, _, _, checked, rfl⟩ := saved
    refine ⟨⟨added, kept, kept⟩, fun before r listed live => ?_⟩
    rcases List.mem_cons.mp listed with rfl | prior
    · exact checked.2.1
    · exact before r prior live
  case restart =>
    subst t
    exact ⟨⟨kept, kept, kept⟩, fun before => before⟩

/-- A lost reply can cause a second delivery of any event. A refusal
changes nothing, so it needs no extra premise in the induction. -/
inductive Run (s : Handoff size) : Handoff size → Prop where
  | here : Run s s
  | save {previous next : Handoff size} {event : Event size} (earlier : Run s previous)
      (saved : previous.step event = some next) : Run s next

theorem Run.durable (run : Run s t) : Durable s t := by
  induction run with
  | here => exact ⟨kept, kept, kept⟩
  | save _ saved ih =>
    have more := (preserve saved).1
    exact ⟨ih.grants.trans more.grants, ih.fences.trans more.fences, ih.decisions.trans more.decisions⟩

theorem Run.current (run : Run s t) (before : Current s) : Current t := by
  induction run with
  | here => exact before
  | save _ saved ih => exact (preserve saved).2 ih

/-- Run the ownership proof on the partition logs. The map contains no
record of grants left over from earlier epochs. -/
theorem Run.ownership {table : RangeMap size} (run : Run (initial table) t) (terms : Nat → Nat) :
    Specification.Ownership (active (t.gates terms)) (acceptedBy (t.gates terms)) := by
  have registered := run.current (fun _ listed _ => listed)
  apply History.ownership (current := t.directory.table) _ terms
  intro gate listed serving
  obtain ⟨r, installed, rfl⟩ := List.mem_map.mp listed
  exact ⟨registered r installed serving, rfl⟩

end QuorumKit.Sharding.Handoff
