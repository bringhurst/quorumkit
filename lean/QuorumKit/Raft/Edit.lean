import QuorumKit.Raft.Append

/-!
# Log edits

The runtime needs lengths for truncation and append. It can leave the
payloads in storage. `planAppend_applies` connects those lengths to the
AppendEntries merge in `Append.lean`.
-/

namespace QuorumKit.Raft

structure LogEdit where
  keep : Nat
  skip : Nat

/-- Keep a prefix of the local log and append an unmatched suffix of the request. -/
def LogEdit.apply {Entry : Type} (edit : LogEdit) (localEntries incoming : List Entry) : List Entry :=
  localEntries.take edit.keep ++ incoming.drop edit.skip

/-- Once the cut is on disk, any complete records from an interrupted
append form a prefix of the result of the full edit. -/
theorem LogEdit.partial_write_prefix {Entry : Type} (edit : LogEdit) (localEntries incoming : List Entry)
    (written : Nat) :
    localEntries.take edit.keep ++ (incoming.drop edit.skip).take written <+: edit.apply localEntries incoming := by
  exact (List.prefix_append_right_inj _).2 (List.take_prefix _ _)

private def LogEdit.shift (edit : LogEdit) : LogEdit :=
  { keep := edit.keep + 1, skip := edit.skip + 1 }

private def editSuffix {Entry : Type} (termOf : Entry → UInt64) :
    Nat → List Entry → List Entry → Option LogEdit
  | _, localEntries, [] => some { keep := localEntries.length, skip := 0 }
  | committed, [], _ :: _ =>
    if committed = 0 then some { keep := 0, skip := 0 } else none
  | committed, localEntry :: localEntries, entry :: incoming =>
    -- Each matching pair saves a disk write. Keep the local copy and skip the incoming one.
    if termOf localEntry = termOf entry then
      (editSuffix termOf committed.pred localEntries incoming).map LogEdit.shift
    else if committed = 0 then
      some { keep := 0, skip := 0 }
    else
      none

/-- Applying a suffix edit gives the same entries as `mergeSuffix`. Both
walk past the same matching entries and stop at the same first conflict. -/
private theorem editSuffix_applies {Entry : Type} (termOf : Entry → UInt64)
    (committed : Nat) (localEntries incoming : List Entry) :
    (editSuffix termOf committed localEntries incoming).map
      (fun edit => edit.apply localEntries incoming) = mergeSuffix termOf committed localEntries incoming := by
  induction incoming generalizing committed localEntries with
  | nil => simp [editSuffix, LogEdit.apply, mergeSuffix]
  | cons entry incoming ih =>
    cases localEntries with
    | nil =>
      by_cases empty : committed = 0 <;> simp [editSuffix, mergeSuffix, empty, LogEdit.apply]
    | cons localEntry localEntries =>
      by_cases same : termOf localEntry = termOf entry
      · rw [editSuffix, mergeSuffix, ite_eq_left same, ite_eq_left same, ← ih]

        -- A matching entry increases both counts by one.
        cases editSuffix termOf committed.pred localEntries incoming with
        | none => rfl
        | some edit => simp [LogEdit.shift, LogEdit.apply]
      · by_cases empty : committed = 0 <;> simp [editSuffix, mergeSuffix, same, empty, LogEdit.apply]

/-- An edit keeps only existing entries. If all incoming entries match,
there is no truncation. Otherwise the kept and skipped suffix entries
are the pairs matched before the first conflict. -/
private theorem editSuffix_counts {Entry : Type} (termOf : Entry → UInt64)
    (committed : Nat) (localEntries incoming : List Entry) (edit : LogEdit)
    (planned : editSuffix termOf committed localEntries incoming = some edit) :
    edit.keep ≤ localEntries.length ∧ edit.skip ≤ incoming.length ∧
      (edit.skip = incoming.length → edit.keep = localEntries.length) ∧
      (edit.skip < incoming.length → edit.keep = edit.skip) := by
  induction incoming generalizing committed localEntries edit with
  | nil =>
    simp [editSuffix] at planned
    subst edit
    simp
  | cons entry incoming ih =>
    cases localEntries with
    | nil =>
      by_cases empty : committed = 0 <;> simp [editSuffix, empty] at planned
      subst edit
      simp
    | cons localEntry localEntries =>
      by_cases same : termOf localEntry = termOf entry
      · simp [editSuffix, same] at planned
        obtain ⟨suffix, rest, rfl⟩ := planned
        obtain ⟨keeps, skips, all, changed⟩ := ih committed.pred localEntries suffix rest
        simpa [LogEdit.shift, keeps, skips] using And.intro all changed
      · by_cases empty : committed = 0 <;> simp [editSuffix, same, empty] at planned
        subst edit
        simp

/-- The part of the old suffix covered by commit stays on disk. At a
conflict the planner can cut only after it has passed that part. -/
private theorem editSuffix_keeps_committed {Entry : Type} (termOf : Entry → UInt64)
    (committed : Nat) (localEntries incoming : List Entry) (edit : LogEdit)
    (planned : editSuffix termOf committed localEntries incoming = some edit) :
    min committed localEntries.length ≤ edit.keep := by
  induction incoming generalizing committed localEntries edit with
  | nil =>
    simp [editSuffix] at planned
    subst edit
    exact Nat.min_le_right _ _
  | cons entry incoming ih =>
    cases localEntries with
    | nil => simp
    | cons localEntry localEntries =>
      by_cases same : termOf localEntry = termOf entry
      · simp [editSuffix, same] at planned
        obtain ⟨suffix, rest, rfl⟩ := planned
        have kept := ih committed.pred localEntries suffix rest
        rw [Nat.pred_eq_sub_one] at kept
        simp only [List.length_cons, LogEdit.shift]
        omega
      · by_cases empty : committed = 0 <;> simp [editSuffix, same, empty] at planned
        subst edit
        simp [empty]

/-- A matching prefix stays on disk even when the request ends in the
middle of it. The edit keeps the whole log when it runs out of input. -/
private theorem editSuffix_keeps_comparable {Entry : Type} (termOf : Entry → UInt64)
    (committed : Nat) {localEntries incoming common : List Entry} {edit : LogEdit}
    (localHas : common <+: localEntries) (compatible : common <+: incoming ∨ incoming <+: common)
    (planned : editSuffix termOf committed localEntries incoming = some edit) : common.length ≤ edit.keep := by
  induction common generalizing committed localEntries incoming edit with
  | nil => simp
  | cons first common ih =>
    cases localEntries with
    | nil => simp at localHas
    | cons old entries =>
      obtain ⟨rfl, diskTail⟩ := List.cons_prefix_cons.mp localHas
      cases incoming with
      | nil =>
        simp [editSuffix] at planned
        subst edit
        simpa using diskTail.length_le
      | cons entry incoming =>
        have ⟨same, tails⟩ : first = entry ∧ (common <+: incoming ∨ incoming <+: common) := by
          rcases compatible with longer | shorter
          · obtain ⟨same, tails⟩ := List.cons_prefix_cons.mp longer
            exact ⟨same, Or.inl tails⟩
          · obtain ⟨same, tails⟩ := List.cons_prefix_cons.mp shorter
            exact ⟨same.symm, Or.inr tails⟩
        subst entry
        simp [editSuffix] at planned
        obtain ⟨suffix, rest, rfl⟩ := planned
        simpa [LogEdit.shift] using ih committed.pred diskTail tails rest

structure AppendEdit where
  log : LogEdit
  committed : Nat

/-- Compute the append result without copying the log payload. -/
def planAppend {Entry : Type} (termOf : Entry → UInt64) (log : LogView Entry)
    (request : AppendRequest Entry) : Option AppendEdit :=
  if termAt termOf log request.prevIndex = some request.prevTerm then
    let prefixLength := request.prevIndex - log.baseIndex
    if log.entries.length < prefixLength then
      none
    else

      -- The edit counts entries in memory. Remove the snapshot prefix from the commit index
      -- first.
      let committedCount := log.committed - log.baseIndex
      let matchedCommit := min request.leaderCommit (request.prevIndex + request.entries.length)
      (editSuffix termOf (committedCount - prefixLength) (log.entries.drop prefixLength) request.entries).map
        fun edit => { log := { edit with keep := prefixLength + edit.keep },
                      committed := max log.committed matchedCommit }
  else
    none

/-- When the request adds entries, the new tip sits at the end of the
request. If it adds nothing, the receiver keeps its entire old log. -/
theorem planAppend_log_counts {Entry : Type} (termOf : Entry → UInt64) (log : LogView Entry)
    (request : AppendRequest Entry) (edit : AppendEdit) (planned : planAppend termOf log request = some edit) :
    edit.log.keep ≤ log.entries.length ∧ edit.log.skip ≤ request.entries.length ∧
      (edit.log.skip = request.entries.length → edit.log.keep = log.entries.length) ∧
      (edit.log.skip < request.entries.length → edit.log.keep = request.prevIndex - log.baseIndex + edit.log.skip) := by
  simp only [planAppend] at planned
  split at planned
  · split at planned
    · contradiction
    · rename_i fits
      simp only [Option.map_eq_some_iff] at planned
      obtain ⟨suffix, rest, rfl⟩ := planned
      obtain ⟨keeps, skips, all, changed⟩ := editSuffix_counts termOf _ _ _ _ rest
      rw [List.length_drop] at keeps all
      dsimp only
      refine ⟨by omega, skips, fun same => ?_, fun advances => ?_⟩
      · have kept := all same
        omega
      · rw [changed advances]
  · contradiction

/-- The cut keeps a prefix already on disk if the request agrees with it
where they overlap. No commit index is needed to protect this prefix. -/
theorem planAppend_keeps_comparable_on_disk {Entry : Type} (termOf : Entry → UInt64)
    (log : LogView Entry) (request : AppendRequest Entry) {edit : AppendEdit} {common : List Entry}
    (localHas : common <+: log.entries)
    (compatible : common.drop (request.prevIndex - log.baseIndex) <+: request.entries ∨
      request.entries <+: common.drop (request.prevIndex - log.baseIndex))
    (planned : planAppend termOf log request = some edit) : common <+: log.entries.take edit.log.keep := by
  simp only [planAppend] at planned
  split at planned
  · split at planned
    · contradiction
    · simp only [Option.map_eq_some_iff] at planned
      obtain ⟨suffix, rest, rfl⟩ := planned
      have localTail : common.drop (request.prevIndex - log.baseIndex) <+:
          log.entries.drop (request.prevIndex - log.baseIndex) := by
        obtain ⟨tail, joined⟩ := localHas
        rw [← joined, List.drop_append]
        exact List.prefix_append _ _
      have kept := editSuffix_keeps_comparable termOf _ localTail compatible rest
      rw [List.length_drop] at kept
      apply List.prefix_of_prefix_length_le localHas (List.take_prefix _ _)
      simp only [List.length_take]
      have fits := localHas.length_le
      omega
  · contradiction

/-- The keep count alone protects every local committed entry after the
snapshot boundary. The returned edit can truncate the old suffix before
writing the new entries without losing any of that committed prefix. -/
theorem planAppend_keeps_committed_on_disk {Entry : Type} (termOf : Entry → UInt64)
    (log : LogView Entry) (request : AppendRequest Entry) (edit : AppendEdit)
    (planned : planAppend termOf log request = some edit) :
    min (log.committed - log.baseIndex) log.entries.length ≤ edit.log.keep := by
  simp only [planAppend] at planned
  split at planned
  · split at planned
    · contradiction
    · rename_i fits
      simp only [Option.map_eq_some_iff] at planned
      obtain ⟨suffix, rest, rfl⟩ := planned
      have kept := editSuffix_keeps_committed termOf _ _ _ _ rest
      rw [List.length_drop] at kept
      dsimp only
      omega
  · contradiction

/-- Recovery can find the truncation followed by only part of the new
suffix. Every such log still begins with the old committed entries. The
result includes zero new entries and says nothing about a reply. -/
theorem planAppend_partial_write_keeps_committed {Entry : Type} (termOf : Entry → UInt64)
    (log : LogView Entry) (request : AppendRequest Entry) (edit : AppendEdit)
    (planned : planAppend termOf log request = some edit) (written : Nat) :
    log.entries.take (log.committed - log.baseIndex) <+:
      log.entries.take edit.log.keep ++ (request.entries.drop edit.log.skip).take written := by
  have keeps := planAppend_keeps_committed_on_disk termOf log request edit planned
  have saved := List.take_prefix_take_left (l := log.entries) keeps
  rw [← List.take_take, List.take_length] at saved
  exact List.prefix_append_of_prefix saved

/-- A term-only view keeps the same entries in play at each position. The
suffix planner consumes the same pair of entries at each matching term. -/
private theorem editSuffix_map_terms {Entry : Type} (termOf : Entry → UInt64)
    (committed : Nat) (localEntries incoming : List Entry) :
    editSuffix id committed (localEntries.map termOf) (incoming.map termOf) =
      editSuffix termOf committed localEntries incoming := by
  induction incoming generalizing committed localEntries with
  | nil => simp [editSuffix]
  | cons entry incoming ih =>
    cases localEntries with
    | nil => simp [editSuffix]
    | cons localEntry localEntries =>
      simp [editSuffix, ih]

/-- The native edit planner reads only terms. The keep and skip counts are
the same when asked to plan over command entries. Entries keep their order
and position in the term view. No command data is needed to find the cut. -/
theorem planAppend_map_terms {Entry : Type} (termOf : Entry → UInt64) (log : LogView Entry)
    (request : AppendRequest Entry) :
    planAppend id (log.mapEntries termOf) (request.mapEntries termOf) = planAppend termOf log request := by
  have sameBoundary : termAt id (log.mapEntries termOf) request.prevIndex =
      termAt termOf log request.prevIndex := by
    simp [termAt, LogView.mapEntries, List.getElem?_map]

  -- The boundary, log length, and number of protected entries agree.
  -- The suffix planner therefore starts in the same place in both views.
  unfold planAppend
  rw [show (request.mapEntries termOf).prevIndex = request.prevIndex from rfl, sameBoundary]
  simp [LogView.mapEntries, AppendRequest.mapEntries, ← List.map_drop, editSuffix_map_terms]

theorem planAppend_applies {Entry : Type} (termOf : Entry → UInt64) (log : LogView Entry)
    (request : AppendRequest Entry) :
    (planAppend termOf log request).map (fun edit =>
      { log with entries := edit.log.apply log.entries request.entries, committed := edit.committed }) =
      appendLog termOf log request := by
  by_cases matched : termAt termOf log request.prevIndex = some request.prevTerm
  · let prefixLength := request.prevIndex - log.baseIndex
    let committed := log.committed - log.baseIndex - prefixLength
    by_cases tooFar : log.entries.length < prefixLength
    · simp [planAppend, appendLog, mergeAfter, matched, tooFar, prefixLength] at *
    · have fits : ¬ log.entries.length < request.prevIndex - log.baseIndex := tooFar
      simp only [planAppend, appendLog, matched, ite_true, mergeAfter, fits, ite_false]
      rw [← editSuffix_applies]

      -- Put the shared prefix back in front of the suffix edit.
      cases editSuffix termOf committed (log.entries.drop prefixLength) request.entries with
      | none => rfl
      | some edit => simp [LogEdit.apply, List.take_add, List.append_assoc]
  · simp [planAppend, appendLog, matched]

/-- The runtime's edit also preserves the order of terms. -/
theorem planAppend_preserves_term_order {Entry : Type} (termOf : Entry → UInt64) (log : LogView Entry)
    (request : AppendRequest Entry) (edit : AppendEdit)
    (localOrder : (log.baseTerm :: log.entries.map termOf).Pairwise (· ≤ ·))
    (incomingOrder : (request.prevTerm :: request.entries.map termOf).Pairwise (· ≤ ·))
    (planned : planAppend termOf log request = some edit) :
    (log.baseTerm :: (edit.log.apply log.entries request.entries).map termOf).Pairwise (· ≤ ·) := by
  have appended : appendLog termOf log request = some
    { log with entries := edit.log.apply log.entries request.entries, committed := edit.committed } := by
    rw [← planAppend_applies, planned]
    rfl
  exact appendLog_preserves_term_order termOf log _ request localOrder incomingOrder appended

end QuorumKit.Raft
