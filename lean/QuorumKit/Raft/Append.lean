import QuorumKit.Raft.Log

/-!
# AppendEntries specification

Check the index and term that precede the new entries. A successful RPC
can move commit through the last entry it matched. See Raft (ATC 2014),
Figure 2 and §5.3. `Edit.lean` turns this reference merge into an edit plan.
-/

namespace QuorumKit.Raft

/-- The first entry in `entries` follows `baseIndex`. The commit index is
absolute, just like the indexes in an append request. -/
structure LogView (Entry : Type) where
  baseIndex : Nat
  baseTerm : UInt64
  entries : List Entry
  committed : Nat

structure AppendRequest (Entry : Type) where
  prevIndex : Nat
  prevTerm : UInt64
  entries : List Entry
  leaderCommit : Nat

/-- Change the entry representation without changing its position. -/
def LogView.mapEntries {Entry Mapped : Type} (f : Entry → Mapped) (log : LogView Entry) : LogView Mapped :=
  { baseIndex := log.baseIndex, baseTerm := log.baseTerm, entries := log.entries.map f, committed := log.committed }

def AppendRequest.mapEntries {Entry Mapped : Type} (f : Entry → Mapped)
    (request : AppendRequest Entry) : AppendRequest Mapped :=
  { prevIndex := request.prevIndex, prevTerm := request.prevTerm,
    entries := request.entries.map f, leaderCommit := request.leaderCommit }

/-- Look up the log term at an absolute index, including the snapshot boundary. -/
def termAt {Entry : Type} (termOf : Entry → UInt64) (log : LogView Entry)
    (index : Nat) : Option UInt64 :=
  -- The snapshot remembers one term at its boundary. The first entry in the list comes one
  -- position later.
  if index < log.baseIndex then
    none
  else if index = log.baseIndex then
    some log.baseTerm
  else
    log.entries[index - log.baseIndex - 1]?.map termOf

private theorem termAt_getElem?_terms {Entry : Type} (termOf : Entry → UInt64) (log : LogView Entry)
    (index : Nat) (within : log.baseIndex ≤ index) :
    termAt termOf log index = (log.baseTerm :: log.entries.map termOf)[index - log.baseIndex]? := by
  cases diff : index - log.baseIndex with
  | zero =>
    have atBase : index = log.baseIndex := by omega
    simp [termAt, atBase]
  | succ n =>
    have pastBase : index ≠ log.baseIndex := by omega
    simp [termAt, Nat.not_lt_of_ge within, pastBase, diff]

/-- Extending the entries leaves each term already visible in the log unchanged. -/
theorem termAt_of_prefix {Entry : Type} (termOf : Entry → UInt64)
    {log : LogView Entry} {entries : List Entry} {index : Nat} {term : UInt64}
    (known : termAt termOf log index = some term) (grew : log.entries <+: entries) :
    termAt termOf { log with entries } index = some term := by
  by_cases before : index < log.baseIndex
  · simp [termAt, before] at known
  by_cases atBase : index = log.baseIndex
  · simpa [termAt, atBase] using known
  simp only [termAt, before, atBase, ite_false, Option.map_eq_some_iff] at known ⊢
  obtain ⟨entry, present, rfl⟩ := known
  obtain ⟨within, equal⟩ := List.getElem?_eq_some_iff.mp present
  exact ⟨entry, (List.prefix_iff_getElem?.mp grew _ within).trans (congrArg some equal), rfl⟩

/-- Update the log for a request from a leader in the current term. Count only
entries that this request matched when advancing the follower's commit index. -/
def appendLog {Entry : Type} (termOf : Entry → UInt64) (log : LogView Entry)
    (request : AppendRequest Entry) : Option (LogView Entry) :=
  if termAt termOf log request.prevIndex = some request.prevTerm then
    let prefixLength := request.prevIndex - log.baseIndex
    let committedCount := log.committed - log.baseIndex

    -- A short batch proves a match only through its last entry. A longer local suffix may
    -- belong to another leader.
    let matchedCommit := min request.leaderCommit (request.prevIndex + request.entries.length)
    (mergeAfter termOf prefixLength committedCount log.entries request.entries).map fun entries =>
      { log with entries, committed := max log.committed matchedCommit }
  else
    none

/-- An accepted batch covers its terms from the matching point onward.
`baseIndex` can be the index of a compacted checkpoint. -/
theorem appendLog_covers_terms {Entry : Type} (termOf : Entry → UInt64)
    {log next : LogView Entry} {request : AppendRequest Entry}
    (ok : appendLog termOf log request = some next) :
    request.prevIndex - log.baseIndex ≤ next.entries.length ∧
      request.entries.map termOf <+: (next.entries.drop (request.prevIndex - log.baseIndex)).map termOf := by
  by_cases matched : termAt termOf log request.prevIndex = some request.prevTerm
  · simp [appendLog, matched] at ok
    obtain ⟨entries, merged, rfl⟩ := ok
    exact mergeAfter_covers_terms termOf merged
  · simp [appendLog, matched] at ok

/-- For a heartbeat the matched index is the previous index. For a
nonempty batch it is the index of its last entry. -/
def AppendRequest.endTerm {Entry : Type} (termOf : Entry → UInt64) (request : AppendRequest Entry) : UInt64 :=
  (request.entries.map termOf).getLastD request.prevTerm

/-- A log with the previous term and the batch has the request's term at
its end. Only the terms are needed for this comparison. -/
theorem termAt_append_end {Entry : Type} (termOf : Entry → UInt64)
    {log : LogView Entry} {request : AppendRequest Entry}
    (previous : termAt termOf log request.prevIndex = some request.prevTerm)
    (batch : request.entries.map termOf <+: (log.entries.drop (request.prevIndex - log.baseIndex)).map termOf) :
    termAt termOf log (request.prevIndex + request.entries.length) = some (request.endTerm termOf) := by
  have base : log.baseIndex ≤ request.prevIndex := by
    by_cases before : request.prevIndex < log.baseIndex
    · simp [termAt, before] at previous
    · exact Nat.le_of_not_gt before

  cases entries : request.entries with
  | nil => simpa [entries, AppendRequest.endTerm] using previous
  | cons entry rest =>
    have pastBase : log.baseIndex < request.prevIndex + (entry :: rest).length := by simp; omega
    let cut := request.prevIndex - log.baseIndex
    have offset : request.prevIndex + (entry :: rest).length - log.baseIndex - 1 = cut + rest.length := by
      simp only [cut, List.length_cons]
      omega
    have within : rest.length < (request.entries.map termOf).length := by simp [entries]
    have copied := List.prefix_iff_getElem?.mp batch rest.length within
    rw [List.map_drop, List.getElem?_drop] at copied
    have last : (request.entries.map termOf)[rest.length] = request.endTerm termOf := by
      simp only [AppendRequest.endTerm, List.getLastD_eq_getLast?, List.getLast?_eq_getElem?,
        show (request.entries.map termOf).length - 1 = rest.length by simp [entries],
        List.getElem?_eq_getElem within, Option.getD_some]
    rw [termAt, ite_eq_right (Nat.not_lt.mpr (Nat.le_of_lt pastBase)), ite_eq_right (Nat.ne_of_gt pastBase),
      offset, ← List.getElem?_map, copied, last]

/-- A successful splice keeps the term at the checked boundary. -/
theorem appendLog_keeps_previous_term {Entry : Type} (termOf : Entry → UInt64)
    {log next : LogView Entry} {request : AppendRequest Entry}
    (ok : appendLog termOf log request = some next) :
    termAt termOf next request.prevIndex = some request.prevTerm := by
  by_cases matched : termAt termOf log request.prevIndex = some request.prevTerm
  · simp [appendLog, matched] at ok
    obtain ⟨entries, merged, rfl⟩ := ok
    have kept := mergeAfter_keeps_previous termOf merged
    by_cases before : request.prevIndex < log.baseIndex
    · simp [termAt, before] at matched
    by_cases atBase : request.prevIndex = log.baseIndex
    · simpa [termAt, atBase] using matched

    -- Log indexes start at one. Subtract the snapshot and then convert to a list offset.
    let offset := request.prevIndex - log.baseIndex - 1
    have within : offset < request.prevIndex - log.baseIndex := by dsimp [offset]; omega
    have same := congrArg (fun records : List Entry => records[offset]?) kept
    simp only [List.getElem?_take_of_lt within] at same
    simpa [termAt, before, atBase, ← same, offset] using matched
  · simp [appendLog, matched] at ok

/-- An accepted request matches the term at its last index, including
when it is a heartbeat with no new entries. -/
theorem appendLog_covers_end_term {Entry : Type} (termOf : Entry → UInt64)
    {log next : LogView Entry} {request : AppendRequest Entry}
    (ok : appendLog termOf log request = some next) :
    termAt termOf next (request.prevIndex + request.entries.length) = some (request.endTerm termOf) := by
  by_cases matched : termAt termOf log request.prevIndex = some request.prevTerm
  · have previous := appendLog_keeps_previous_term termOf ok
    have batch := (appendLog_covers_terms termOf ok).2
    simp [appendLog, matched] at ok
    obtain ⟨entries, _, rfl⟩ := ok
    exact termAt_append_end termOf previous batch
  · simp [appendLog, matched] at ok

/-- The matched prefix and the protected part of the suffix keep their
original entries. This is a local preservation result for one append. -/
theorem appendLog_keeps_committed {Entry : Type} (termOf : Entry → UInt64)
    (log next : LogView Entry) (request : AppendRequest Entry)
    (ok : appendLog termOf log request = some next) :
    next.entries.take (log.committed - log.baseIndex) = log.entries.take (log.committed - log.baseIndex) := by
  by_cases matched : termAt termOf log request.prevIndex = some request.prevTerm
  · simp [appendLog, matched] at ok
    obtain ⟨entries, merged, rfl⟩ := ok
    exact mergeAfter_keeps_committed termOf _ _ _ _ entries merged
  · simp [appendLog, matched] at ok

/-- The follower's merge preserves the source of every installed entry.
The offset converts the request's absolute index to the log's list index. -/
theorem appendLog_entry_source {Entry : Type} (termOf : Entry → UInt64)
    (log next : LogView Entry) (request : AppendRequest Entry) (index : Nat) (entry : Entry)
    (ok : appendLog termOf log request = some next) (present : next.entries[index]? = some entry) :
    log.entries[index]? = some entry ∨
      ((request.prevIndex - log.baseIndex) ≤ index ∧
        request.entries[index - (request.prevIndex - log.baseIndex)]? = some entry) := by
  by_cases matched : termAt termOf log request.prevIndex = some request.prevTerm
  · simp [appendLog, matched] at ok
    obtain ⟨entries, merged, rfl⟩ := ok
    exact mergeAfter_entry_source termOf _ _ _ _ entries index entry merged present
  · simp [appendLog, matched] at ok

theorem appendLog_commit_monotone {Entry : Type} (termOf : Entry → UInt64)
    (log next : LogView Entry) (request : AppendRequest Entry)
    (ok : appendLog termOf log request = some next) : log.committed ≤ next.committed := by
  by_cases matched : termAt termOf log request.prevIndex = some request.prevTerm
  · simp [appendLog, matched] at ok
    obtain ⟨_, _, rfl⟩ := ok
    exact Nat.le_max_left ..
  · simp [appendLog, matched] at ok

/-- Merge an ordered batch after the term at the request's starting index.
The result keeps the snapshot boundary and log terms in order. -/
theorem appendLog_preserves_term_order {Entry : Type} (termOf : Entry → UInt64)
    (log next : LogView Entry) (request : AppendRequest Entry)
    (localOrder : (log.baseTerm :: log.entries.map termOf).Pairwise (· ≤ ·))
    (incomingOrder : (request.prevTerm :: request.entries.map termOf).Pairwise (· ≤ ·))
    (ok : appendLog termOf log request = some next) :
    (next.baseTerm :: next.entries.map termOf).Pairwise (· ≤ ·) := by
  by_cases matched : termAt termOf log request.prevIndex = some request.prevTerm
  · simp [appendLog, matched] at ok
    obtain ⟨entries, merged, rfl⟩ := ok
    have within : log.baseIndex ≤ request.prevIndex := by
      by_cases below : request.prevIndex < log.baseIndex
      · simp [termAt, below] at matched
      · exact Nat.le_of_not_gt below
    have atPrefix := (termAt_getElem?_terms termOf log request.prevIndex within).symm.trans matched
    exact mergeAfter_preserves_term_order termOf _ _ _ _ _ _ _ atPrefix localOrder incomingOrder merged
  · simp [appendLog, matched] at ok

private def exampleLog : LogView UInt64 :=
  { baseIndex := 4, baseTerm := 2, entries := [2, 3, 4], committed := 5 }

example :
    (appendLog id exampleLog { prevIndex := 5, prevTerm := 2, entries := [5], leaderCommit := 9 }).map
      (fun next => (next.entries, next.committed)) = some ([2, 5], 6) := by decide

example :
    (appendLog id exampleLog { prevIndex := 4, prevTerm := 1, entries := [], leaderCommit := 9 }).isNone =
      true := by decide

end QuorumKit.Raft
