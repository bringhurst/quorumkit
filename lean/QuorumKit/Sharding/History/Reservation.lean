import QuorumKit.Sharding.History.Handoff

/-!
# Which edit did the participants approve?

Keep the original rows and the list of groups under one operation ID.
First show that advancing a task changes only its stage. Then follow a
saved decision through every later operation, including edits elsewhere
on the ring. Only the recorded commit and the matching local stops can
publish the replacement rows.
-/

namespace QuorumKit.Sharding.Handoff

variable {size : Nat} {s t : Handoff size} {operation : Nat} {book next : Directory size}
  {edit : Edit size} {task : Task size} {groups : List Nat} {event : Event size}
  {command : Command} {result : Decision}

/-- Replacing a task moves it to the front of the journal. Removing its
old entry cannot hide a reservation for another operation. -/
private theorem erase_other (tasks : List (Task size)) (other : task.edit.operation ≠ operation) :
    (tasks.erase task).find? (·.edit.operation == operation) =
      tasks.find? (·.edit.operation == operation) := by
  induction tasks with
  | nil => rfl
  | cons head tail ih =>
    by_cases same : head = task
    · subst head
      simp [other]
    · rw [List.erase_cons_tail (by simpa using same)]
      simp only [List.find?_cons, ih]

/-- `groups` includes the neighbors from the original map. Recomputing
it from a later map could change the set of votes needed for recovery. -/
def BoundTo (book : Directory size) (edit : Edit size) (groups : List Nat) : Prop :=
  ∃ stage, book.lookup edit.operation = some ⟨edit, groups, stage⟩

private theorem advance (lookup : book.lookup operation = some task)
    (saved : book.apply operation command = some next) (before : BoundTo book edit groups) :
    BoundTo next edit groups := by
  obtain ⟨old, found⟩ := before
  have id : task.edit.operation = operation := by simpa using List.find?_some lookup

  -- The publish step also swaps the map. All successful steps record
  -- the new stage in the same place in the task list.
  have changed : ∃ stage, next.tasks = { task with stage } :: book.tasks.erase task := by
    cases state : task.advance (book.version + 1) command with
    | none => simp [Directory.apply, lookup, state] at saved
    | some stage =>
      refine ⟨stage, ?_⟩
      cases stage <;> simp [Directory.apply, lookup, state, Option.bind_eq_some_iff] at saved
      case published => obtain ⟨_, _, rfl⟩ := saved; rfl
      all_goals subst next; rfl

  obtain ⟨stage, updated⟩ := changed
  by_cases same : operation = edit.operation
  · rw [same, found] at lookup
    cases lookup
    exact ⟨stage, by simp [Directory.lookup, updated]⟩
  · refine ⟨old, ?_⟩
    unfold Directory.lookup
    rw [updated, List.find?_cons_of_neg (by simp [id, same]), erase_other _ (by rwa [id])]
    exact found

private theorem reserve (saved : book.reserve edit = some next) :
    BoundTo next edit (edit.participants book.table) ∧
    ∀ old peers, BoundTo book old peers → BoundTo next old peers := by
  have fresh := (History.reserved saved).2.2
  simp [Directory.reserve, guard] at saved
  split at saved <;> try contradiction
  split at saved <;> try contradiction
  cases saved
  refine ⟨⟨.intent, by simp [Directory.lookup]⟩, ?_⟩
  rintro old peers ⟨stage, lookup⟩
  have different : old.operation ≠ edit.operation := (fresh _ (List.mem_of_find?_eq_some lookup)).1
  exact ⟨stage, by simpa [Directory.lookup, Ne.symm different] using lookup⟩

/-- No later save can bind the ID to another edit, including one with
the same groups and different assignment epochs. -/
theorem Run.bound (run : Run s t) (before : BoundTo s.directory edit groups) :
    BoundTo t.directory edit groups := by
  induction run with
  | here => exact before
  | @save previous next event _ saved ih =>
    cases event <;> simp [step, guard, Option.bind_eq_some_iff] at saved
    case reserve =>
      obtain ⟨_, reserved, rfl⟩ := saved
      exact (reserve reserved).2 _ _ ih
    case update =>
      obtain ⟨_, lookup, _, _, changed, rfl⟩ := saved
      exact advance lookup changed ih
    case restart => subst next; exact ih
    all_goals obtain ⟨_, _, _, _, rfl⟩ := saved; exact ih

theorem Run.reserved (reservation : s.step (.reserve edit) = some t) {later : Handoff size}
    (run : Run t later) : BoundTo later.directory edit (edit.participants s.directory.table) := by
  simp [step, Option.bind_eq_some_iff] at reservation
  obtain ⟨_, saved, rfl⟩ := reservation
  exact run.bound (reserve saved).1

private theorem choices (saved : s.step event = some t) :
    t.decisions = s.decisions ∨ ∃ d, t.decisions = d :: s.decisions ∧
      ∀ prior ∈ s.decisions, prior.operation ≠ d.operation := by
  cases event <;> simp [step, guard, Option.bind_eq_some_iff] at saved
  case decide =>
    obtain ⟨_, _, _, first, rfl⟩ := saved
    exact .inr ⟨_, rfl, first⟩
  case reserve => obtain ⟨_, _, rfl⟩ := saved; exact .inl rfl
  case update => obtain ⟨_, _, _, _, _, rfl⟩ := saved; exact .inl rfl
  case restart => subst t; exact .inl rfl
  all_goals obtain ⟨_, _, _, _, rfl⟩ := saved; exact .inl rfl

/-- A delayed abort can never undo a commit. This applies even at the
cut between the two partition stops of a merge. -/
theorem Run.once {table : RangeMap size} (run : Run (initial table) t) :
    (t.decisions.map Decision.operation).Nodup := by
  induction run with
  | here => exact List.nodup_nil
  | save _ saved ih =>
    rcases choices saved with same | ⟨d, more, first⟩
    · rwa [same]
    · rw [more, List.map_cons, List.nodup_cons]
      refine ⟨?_, ih⟩
      rintro prior
      obtain ⟨earlier, member, matchId⟩ := List.mem_map.mp prior
      exact first earlier member matchId

/-- A stop in the directory's evidence came from the partition group
holding this assignment. Follow the fence back to the save that added
it. No other event, including a restart, can produce that record. -/
theorem Run.fence_origin {table : RangeMap size} {row : Row size} (run : Run (initial table) t)
    (present : Fence.mk operation row ∈ t.fences) :
    ∃ (before after : Handoff size) (task : Task size), before.step (.stop operation row) = some after ∧
      before.directory.lookup operation = some task ∧ row ∈ task.edit.sources ∧
      row ∈ before.installed ∧ decision task true ∈ before.decisions ∧ Run after t := by
  induction run with
  | here => simp [initial] at present
  | @save previous next event earlier saved ih =>
    by_cases old : Fence.mk operation row ∈ previous.fences
    · obtain ⟨start, finish, source, stopped, found, member, grant, commit, tail⟩ := ih old
      exact ⟨start, finish, source, stopped, found, member, grant, commit, .save tail saved⟩

    -- This save must add the missing fence. A different operation or
    -- another row on the same machine leaves the target absent.
    have change := saved
    cases event <;> simp [step, guard, Option.bind_eq_some_iff] at change
    case stop =>
      obtain ⟨task, found, ⟨_, member, commit⟩, ⟨grant, _⟩, rfl⟩ := change
      simp [old] at present
      obtain ⟨rfl, rfl⟩ := present
      exact ⟨_, _, task, saved, found, member, grant, commit, .here⟩
    case reserve => obtain ⟨_, _, rfl⟩ := change; exact absurd present old
    case update => obtain ⟨_, _, _, _, _, rfl⟩ := change; exact absurd present old
    case restart => subst next; exact absurd present old
    all_goals obtain ⟨_, _, _, _, rfl⟩ := change; exact absurd present old

/-- A commit alone cannot change the map. Each source group must have
saved a stop for this operation and the copy must match the seal. -/
theorem publication (saved : s.step (.update operation (.publish result)) = some t) :
    ∃ task image, s.directory.lookup operation = some task ∧ task.stage = .verified image ∧
      result = decision task true ∧ result ∈ s.decisions ∧
      ∀ row ∈ task.edit.sources, Fence.mk operation row ∈ s.fences := by
  simp [step, permitted, stopped, guard, Option.bind_eq_some_iff] at saved
  obtain ⟨task, found, ⟨fences, committed⟩, _, changed, _⟩ := saved
  -- The only transition on this command starts at the verified image.
  simp [Directory.apply, found, Option.bind_eq_some_iff] at changed
  obtain ⟨stage, transition, _⟩ := changed
  cases prior : task.stage <;> simp [Task.advance, prior] at transition
  exact ⟨task, _, found, prior, transition.1, committed, fences⟩

end QuorumKit.Sharding.Handoff
