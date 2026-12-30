import QuorumKit.HistoryChecks.Proofs.AppendTrace

/-!
# Can a later row change a saved record?

Follow the recorder from the opening row. A save extends the list.
Expiration moves the first readable offset to the end of a closed
segment. Track the start of each segment through roll and recovery
so that even an empty segment cannot move that offset backwards.
-/

namespace QuorumKit.HistoryChecks.AppendTrace
open Recording

variable {s t : State} {kind : String} {args : List Nat}

/-- A later check on the same row only runs if the earlier one passed. -/
theorem checked {α : Type} {ok : Bool} {message : String} {next : Unit → Except String α} {result : α} :
    (require ok message >>= next) = .ok result ↔ ok ∧ next () = .ok result := by
  cases ok <;> simp [require, bind, Except.bind]

/-- Indexes count from the origin. The target is the segment that will
become active when the writer sees the new link. -/
private structure Ranges (s : State) : Prop where
  active : s.active.start ≤ s.records.length
  closed : ∀ old ∈ s.closed, old.source.start ≤ old.stop
  planned : ∀ m, s.phase = .moving m → m.target.start ≤ s.records.length

private structure Extends (s t : State) : Prop where
  valid : Ranges t
  log : t.log = s.log
  records : s.records <+: t.records
  start : s.start ≤ t.start

private theorem Ranges.phase (valid : Ranges s) {p : Phase} (same : ∀ m, p ≠ .moving m) :
    Extends s { s with phase := p } := by
  exact ⟨⟨valid.active, valid.closed, fun m h => (same m h).elim⟩, rfl, List.prefix_refl _, Nat.le_refl _⟩

-- Flushes, acknowledgments and the commit leave the result table
-- alone. The recorder still needs the separate save row.
private theorem replication (valid : Ranges s) {b : Batch}
    (ok : replicate s b kind args = .ok t) : Extends s t := by
  unfold replicate at ok
  split at ok <;> simp only [checked, pure, Except.pure, Except.ok.injEq, throw, MonadExcept.throw] at ok
  · obtain ⟨_, _, rfl⟩ := ok
    exact valid.phase (by simp)
  · obtain ⟨_, rfl⟩ := ok
    exact valid.phase (by simp)
  · unfold commit at ok
    split at ok <;> try contradiction
    split at ok <;> try contradiction
    cases ok
    exact valid.phase (by simp)
  · contradiction

private theorem moving (valid : Ranges s) {m : Move} (started : s.phase = .moving m)
    (ok : move s m kind args = .ok t) : Extends s t := by
  have target := valid.planned m started

  unfold move at ok
  split at ok
  · simp only [checked, pure, Except.pure, Except.ok.injEq] at ok
    obtain ⟨_, rfl⟩ := ok
    exact ⟨⟨valid.active, valid.closed, by simpa using target⟩, rfl, List.prefix_refl _, Nat.le_refl _⟩

  split at ok <;> simp only [checked, pure, Except.pure, Except.ok.injEq, throw, MonadExcept.throw] at ok
  case h_6 =>
    -- Activation carries the old start into the closed list. Its end is
    -- the current count. The target was fixed when the roll began.
    obtain ⟨_, rfl⟩ := ok
    refine ⟨⟨target, ?_, by simp⟩, rfl, List.prefix_refl _, Nat.le_refl _⟩
    intro old member
    rcases List.mem_append.mp member with prior | added
    · exact valid.closed old prior
    · obtain rfl := List.mem_singleton.mp added
      exact valid.active
  case h_7 => contradiction

  -- A crash clears pending reports. None of these rows changes the
  -- reserved start, even if the coordinator must recover the intent.
  all_goals
    first | obtain ⟨_, _, rfl⟩ := ok | obtain ⟨_, rfl⟩ := ok
    exact ⟨⟨valid.active, valid.closed, by simpa using target⟩, rfl, List.prefix_refl _, Nat.le_refl _⟩

private theorem idle_step (valid : Ranges s) (ok : idle s kind args = .ok t) : Extends s t := by
  unfold idle at ok
  split at ok <;> try simp only [checked, pure, Except.pure, Except.ok.injEq, throw, MonadExcept.throw] at ok
  · unfold call at ok
    simp only [checked] at ok
    obtain ⟨_, _, next⟩ := ok

    -- A retry goes straight to delivery. A new ID starts a request.
    -- Both paths change the stream sequence and leave the log alone.
    split at next <;> simp only [pure, Except.pure, bind, Except.bind] at next
    · split at next <;> try contradiction
      cases next
      exact ⟨⟨valid.active, valid.closed, by simp⟩, rfl, List.prefix_refl _, Nat.le_refl _⟩
    · cases next
      exact ⟨⟨valid.active, valid.closed, by simp⟩, rfl, List.prefix_refl _, Nat.le_refl _⟩
  · simp only [beginMove, checked, pure, Except.pure, Except.ok.injEq] at ok
    obtain ⟨_, rfl⟩ := ok
    exact ⟨⟨valid.active, valid.closed, by simp⟩, rfl, List.prefix_refl _, Nat.le_refl _⟩
  · obtain ⟨_, rfl⟩ := ok
    exact ⟨valid, rfl, List.prefix_refl _, Nat.le_refl _⟩
  · obtain ⟨_, rfl⟩ := ok
    exact ⟨valid, rfl, List.prefix_refl _, Nat.le_refl _⟩
  · obtain ⟨_, rfl⟩ := ok
    exact valid.phase (by simp)
  · split at ok <;> try contradiction
    rename_i old found

    -- The next closed segment starts at the old cursor. It can be
    -- empty, so consuming it may leave the cursor in place.
    simp only [checked, Bool.and_eq_true, beq_iff_eq, Except.ok.injEq] at ok
    obtain ⟨⟨⟨_, start⟩, rfl⟩, rfl⟩ := ok
    exact ⟨⟨valid.active, valid.closed, valid.planned⟩, rfl, List.prefix_refl _,
      start ▸ valid.closed old (List.mem_of_getElem? found)⟩
  · obtain ⟨_, rfl⟩ := ok
    exact ⟨valid, rfl, List.prefix_refl _, Nat.le_refl _⟩
  · contradiction

private theorem progress (valid : Ranges s) (ok : step s kind args = .ok t) : Extends s t := by
  unfold step at ok
  split at ok
  · exact idle_step valid ok
  · simp only [checked, pure, Except.pure, Except.ok.injEq] at ok
    obtain ⟨_, rfl⟩ := ok
    exact valid.phase (by simp)
  · exact replication valid ok
  · -- Only the save row appends a record. It leaves every earlier
    -- index in place and extends the active range by one.
    simp only [checked, save, pure, Except.pure, Except.ok.injEq] at ok
    obtain ⟨_, _, rfl⟩ := ok
    refine ⟨⟨?_, valid.closed, by simp⟩, rfl, ⟨[_], rfl⟩, Nat.le_refl _⟩
    exact Nat.le_trans valid.active (by simp)
  · simp only [checked, pure, Except.pure, Except.ok.injEq] at ok
    obtain ⟨_, rfl⟩ := ok
    exact valid.phase (by simp)
  · rename_i m started
    exact moving valid started ok
  · split at ok <;> try contradiction
    have next := (checked.mp ok).2
    unfold fresh at next
    split at next <;> try contradiction
    dsimp only at next
    split at next <;> try contradiction
    cases next
    exact valid.phase (by intro m; split <;> simp)
  · split at ok <;> try contradiction
    simp only [checked, pure, Except.pure, Except.ok.injEq] at ok
    obtain ⟨_, rfl⟩ := ok
    exact valid.phase (by intro m; split <;> simp)

-- Keep the range invariant at every cut. A later expiration may use
-- a segment closed many rows before the current one.
private theorem advances {rows : List Row} (valid : Ranges s) (ok : replay s rows = .ok t) : Extends s t := by
  induction rows generalizing s with
  | nil =>
    change Except.ok s = Except.ok t at ok
    cases ok
    exact ⟨valid, rfl, List.prefix_refl _, Nat.le_refl _⟩
  | cons row rows ih =>
    simp only [replay, List.foldlM_cons] at ok
    cases first : step s row.kind row.args with
    | error reason =>
      rw [first] at ok
      contradiction
    | ok next =>
      rw [first] at ok
      have one := progress valid first
      have rest := ih one.valid ok
      exact ⟨rest.valid, rest.log.trans one.log, one.records.trans rest.records, Nat.le_trans one.start rest.start⟩

/-- Replay the remaining rows from the state at a cut. A bad row in
the suffix keeps the line number it had in the original recording. -/
theorem replay_append {first : List Row} (ok : replay s first = .ok t) (rest : List Row) :
    replay s (first ++ rest) = replay t rest := by
  unfold replay at *
  rw [List.foldlM_append, ok]
  rfl

/-- The first cut can be anywhere in the recording, including between
saving an append and losing the producer's reply. -/
theorem replay_prefix {log : Nat} {a : Assignment} {first rest : List Row} (base : a.start = 0)
    (before : replay { log, active := a } first = .ok s) (after : replay s rest = .ok t) :
    t.log = s.log ∧ s.records <+: t.records ∧ s.start ≤ t.start := by
  have initial : Ranges { log, active := a } := ⟨by simp [base], by simp, by simp⟩
  have atCut := advances initial before
  have later := advances atCut.valid after
  exact ⟨later.log, later.records, later.start⟩

end QuorumKit.HistoryChecks.AppendTrace
