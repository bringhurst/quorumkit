/-!
# Log merge

Start after a prefix known to match. Keep matching entries and replace
from the first conflict. See Raft (ATC 2014), Figure 2 and §5.3.
-/

namespace QuorumKit.Raft

/-- Merge the suffix after a matching log entry. `committed` counts the entries
in this suffix that have already committed. The payload stays opaque. -/
def mergeSuffix {Entry : Type} (termOf : Entry → UInt64) :
    Nat → List Entry → List Entry → Option (List Entry)
  | _, localEntries, [] => some localEntries
  | committed, [], entry :: incoming =>
    if committed = 0 then some (entry :: incoming) else none
  | committed, localEntry :: localEntries, entry :: incoming =>
    -- Compare the first pair. Once the terms differ, every entry left in the local suffix
    -- is a candidate for replacement.
    if termOf localEntry = termOf entry then
      (mergeSuffix termOf committed.pred localEntries incoming).map (localEntry :: ·)
    else if committed = 0 then
      some (entry :: incoming)
    else
      none

/-- A successful suffix merge covers each incoming term in order. Entries
with the same term can stay on disk, so the conclusion compares terms. -/
private theorem mergeSuffix_covers_terms {Entry : Type} (termOf : Entry → UInt64)
    {committed : Nat} {localEntries incoming merged : List Entry}
    (ok : mergeSuffix termOf committed localEntries incoming = some merged) :
    incoming.map termOf <+: merged.map termOf := by
  induction incoming generalizing committed localEntries merged with
  | nil => simp
  | cons entry incoming ih =>
    cases localEntries with
    | nil =>
      by_cases empty : committed = 0 <;> simp [mergeSuffix, empty] at ok
      subst merged
      exact List.prefix_rfl
    | cons localEntry localEntries =>
      by_cases same : termOf localEntry = termOf entry
      · simp [mergeSuffix, same] at ok
        obtain ⟨suffix, rest, rfl⟩ := ok
        simpa [same, List.cons_prefix_cons] using ih rest
      · by_cases empty : committed = 0 <;> simp [mergeSuffix, same, empty] at ok
        subst merged
        exact List.prefix_rfl

/-- A successful merge leaves the committed prefix untouched. At each
matching entry, carry the same obligation into the remaining suffix. -/
theorem mergeSuffix_keeps_committed {Entry : Type} (termOf : Entry → UInt64)
    (committed : Nat) (localEntries incoming merged : List Entry)
    (ok : mergeSuffix termOf committed localEntries incoming = some merged) :
    merged.take committed = localEntries.take committed := by
  induction incoming generalizing committed localEntries merged with
  | nil =>
    simp [mergeSuffix] at ok
    subst merged
    rfl
  | cons entry tail ih =>
    cases localEntries with
    | nil =>
      by_cases empty : committed = 0
      · simp [empty]
      · simp [mergeSuffix, empty] at ok
    | cons localEntry localTail =>
      by_cases same : termOf localEntry = termOf entry
      · simp [mergeSuffix, same] at ok
        obtain ⟨rest, suffix, rfl⟩ := ok
        cases committed with
        | zero => rfl
        | succ count =>
          have kept := ih count localTail rest suffix
          simp [kept]
      · by_cases empty : committed = 0
        · simp [empty]
        · simp [mergeSuffix, same, empty] at ok

/-- A merge keeps an entry at its suffix index or copies an entry at that
same index from the incoming suffix. Matching terms move both cursors by
one. A conflict makes the merge copy the rest of the incoming suffix. -/
private theorem mergeSuffix_entry_source {Entry : Type} (termOf : Entry → UInt64)
    (committed : Nat) (localEntries incoming merged : List Entry) (index : Nat) (entry : Entry)
    (ok : mergeSuffix termOf committed localEntries incoming = some merged)
    (present : merged[index]? = some entry) : localEntries[index]? = some entry ∨ incoming[index]? = some entry := by
  induction incoming generalizing localEntries committed merged index with
  | nil =>
    simp [mergeSuffix] at ok
    subst merged
    exact Or.inl present
  | cons head incoming ih =>
    cases localEntries with
    | nil =>
      by_cases empty : committed = 0 <;> simp [mergeSuffix, empty] at ok
      subst merged
      exact Or.inr present
    | cons prior localEntries =>
      by_cases same : termOf prior = termOf head
      · simp [mergeSuffix, same] at ok
        obtain ⟨tail, rest, rfl⟩ := ok
        cases index with
        | zero => exact Or.inl present
        | succ index => exact ih committed.pred localEntries tail index rest present
      · by_cases empty : committed = 0 <;> simp [mergeSuffix, same, empty] at ok
        subst merged
        exact Or.inr present

private theorem prepend_ordered {prior first : UInt64} {tail : List UInt64}
    (lower : prior ≤ first) (ordered : (first :: tail).Pairwise (· ≤ ·)) :
    (prior :: first :: tail).Pairwise (· ≤ ·) := by
  refine List.pairwise_cons.mpr ⟨?_, ordered⟩
  intro term member
  rcases List.mem_cons.mp member with rfl | later
  · exact lower
  · exact UInt64.le_trans lower ((List.pairwise_cons.mp ordered).1 term later)

/-- A splice after a matching term keeps the terms in order. At a matching
entry, recurse with that entry's term as the common boundary. -/
theorem mergeSuffix_preserves_term_order {Entry : Type} (termOf : Entry → UInt64)
    (prior : UInt64) (committed : Nat) (localEntries incoming merged : List Entry)
    (localOrder : (prior :: localEntries.map termOf).Pairwise (· ≤ ·))
    (incomingOrder : (prior :: incoming.map termOf).Pairwise (· ≤ ·))
    (ok : mergeSuffix termOf committed localEntries incoming = some merged) :
    (prior :: merged.map termOf).Pairwise (· ≤ ·) := by
  induction incoming generalizing prior committed localEntries merged with
  | nil =>
    simp [mergeSuffix] at ok
    subst merged
    exact localOrder
  | cons entry incoming ih =>
    cases localEntries with
    | nil =>
      by_cases empty : committed = 0
      · simp [mergeSuffix, empty] at ok
        subst merged
        exact incomingOrder
      · simp [mergeSuffix, empty] at ok
    | cons localEntry localEntries =>
      by_cases same : termOf localEntry = termOf entry
      · simp [mergeSuffix, same] at ok
        obtain ⟨rest, suffix, rfl⟩ := ok
        have ⟨lower, localTail⟩ := List.pairwise_cons.mp localOrder
        have incomingTail : (termOf localEntry :: incoming.map termOf).Pairwise (· ≤ ·) := by
          simpa only [same, List.map_cons] using (List.pairwise_cons.mp incomingOrder).2
        have ordered := ih (termOf localEntry) committed.pred localEntries rest localTail incomingTail suffix
        exact prepend_ordered (lower (termOf localEntry) (by simp)) ordered
      · by_cases empty : committed = 0
        · simp [mergeSuffix, same, empty] at ok
          subst merged
          exact incomingOrder
        · simp [mergeSuffix, same, empty] at ok

/-- Replace entries after a matched prefix. Both counts are relative to the
snapshot boundary. The caller checks the term at the prefix boundary. -/
def mergeAfter {Entry : Type} (termOf : Entry → UInt64) (prefixLength committed : Nat)
    (localEntries incoming : List Entry) : Option (List Entry) :=
  -- A request starting past the tip would leave a hole in the log.
  if localEntries.length < prefixLength then
    none
  else
    (mergeSuffix termOf (committed - prefixLength) (localEntries.drop prefixLength) incoming).map
      (localEntries.take prefixLength ++ ·)

/-- Compare the batch with the terms at its starting point in the edited log. -/
theorem mergeAfter_covers_terms {Entry : Type} (termOf : Entry → UInt64)
    {cut committed : Nat} {localEntries incoming merged : List Entry}
    (ok : mergeAfter termOf cut committed localEntries incoming = some merged) :
    cut ≤ merged.length ∧ incoming.map termOf <+: (merged.drop cut).map termOf := by
  simp only [mergeAfter] at ok
  split at ok
  · contradiction
  · rename_i fits
    obtain ⟨suffix, mergedSuffix, rfl⟩ := Option.map_eq_some_iff.mp ok
    have atCut : (localEntries.take cut).length = cut := by simp [Nat.min_eq_left (Nat.le_of_not_gt fits)]
    refine ⟨by simp [atCut], ?_⟩
    rw [List.drop_left' atCut]
    exact mergeSuffix_covers_terms termOf mergedSuffix

/-- A successful splice does not change any entry before the cut. -/
theorem mergeAfter_keeps_previous {Entry : Type} (termOf : Entry → UInt64)
    {cut committed : Nat} {localEntries incoming merged : List Entry}
    (ok : mergeAfter termOf cut committed localEntries incoming = some merged) :
    merged.take cut = localEntries.take cut := by
  simp only [mergeAfter] at ok
  split at ok
  · contradiction
  · rename_i fits
    obtain ⟨suffix, _, rfl⟩ := Option.map_eq_some_iff.mp ok
    have atCut : (localEntries.take cut).length = cut := by simp [Nat.min_eq_left (Nat.le_of_not_gt fits)]
    exact List.take_left' atCut

/-- Each installed entry comes from the old log at its original index or
from the request at the index after the matched prefix. Adding the prefix
back does not change the index the leader assigned to an entry. -/
theorem mergeAfter_entry_source {Entry : Type} (termOf : Entry → UInt64)
    (prefixLength committed : Nat) (localEntries incoming merged : List Entry) (index : Nat) (entry : Entry)
    (ok : mergeAfter termOf prefixLength committed localEntries incoming = some merged)
    (present : merged[index]? = some entry) :
    localEntries[index]? = some entry ∨
      (prefixLength ≤ index ∧ incoming[index - prefixLength]? = some entry) := by
  unfold mergeAfter at ok
  split at ok
  · contradiction
  · rename_i fits
    have length : (localEntries.take prefixLength).length = prefixLength := by
      simp [Nat.min_eq_left (Nat.le_of_not_gt fits)]
    simp at ok
    obtain ⟨tail, suffix, rfl⟩ := ok

    by_cases before : index < prefixLength
    · -- The entries before the cut come straight from the receiver's log.
      rw [List.getElem?_append_left (by simpa [length] using before), List.getElem?_take_of_lt before] at present
      exact Or.inl present
    · -- Beyond the cut, remove the prefix from both suffix indexes.
      have atOrAfter := Nat.le_of_not_gt before
      rw [List.getElem?_append_right (by simpa [length] using atOrAfter), length] at present
      rcases mergeSuffix_entry_source termOf _ _ _ _ _ _ suffix present with kept | received
      · rw [List.getElem?_drop, Nat.add_sub_of_le atOrAfter] at kept
        exact Or.inl kept
      · exact Or.inr ⟨atOrAfter, received⟩

private theorem mergeAfter_cons {Entry : Type} (termOf : Entry → UInt64)
    (prefixLength committed : Nat) (entry : Entry) (localEntries incoming : List Entry) :
    mergeAfter termOf (prefixLength + 1) committed (entry :: localEntries) incoming =
      (mergeAfter termOf prefixLength committed.pred localEntries incoming).map (entry :: ·) := by
  have count : committed - (prefixLength + 1) = committed.pred - prefixLength := by
    simp only [Nat.pred_eq_sub_one]
    omega
  simp [mergeAfter, count]
  split
  · rfl
  · simp [Option.map_map, Function.comp_def]

/-- Keeping the prefix moves the boundary one entry at a time. The splice
starts at the term the request names. -/
theorem mergeAfter_preserves_term_order {Entry : Type} (termOf : Entry → UInt64)
    (prior matched : UInt64) (prefixLength committed : Nat) (localEntries incoming merged : List Entry)
    (atPrefix : (prior :: localEntries.map termOf)[prefixLength]? = some matched)
    (localOrder : (prior :: localEntries.map termOf).Pairwise (· ≤ ·))
    (incomingOrder : (matched :: incoming.map termOf).Pairwise (· ≤ ·))
    (ok : mergeAfter termOf prefixLength committed localEntries incoming = some merged) :
    (prior :: merged.map termOf).Pairwise (· ≤ ·) := by
  induction prefixLength generalizing prior committed localEntries merged with
  | zero =>
    simp at atPrefix
    subst matched
    simp [mergeAfter] at ok
    exact mergeSuffix_preserves_term_order termOf prior committed localEntries incoming merged
      localOrder incomingOrder ok
  | succ n ih =>
    cases localEntries with
    | nil => simp at atPrefix
    | cons entry localEntries =>
      rw [mergeAfter_cons] at ok
      simp only [Option.map_eq_some_iff] at ok
      obtain ⟨rest, suffix, rfl⟩ := ok
      have ⟨lower, localTail⟩ := List.pairwise_cons.mp localOrder
      have ordered := ih (termOf entry) committed.pred localEntries rest (by simpa using atPrefix)
        localTail suffix
      exact prepend_ordered (lower (termOf entry) (by simp)) ordered

theorem mergeAfter_keeps_committed {Entry : Type} (termOf : Entry → UInt64)
    (prefixLength committed : Nat) (localEntries incoming merged : List Entry)
    (ok : mergeAfter termOf prefixLength committed localEntries incoming = some merged) :
    merged.take committed = localEntries.take committed := by
  by_cases tooFar : localEntries.length < prefixLength
  · simp [mergeAfter, tooFar] at ok
  · have within : prefixLength ≤ localEntries.length := Nat.le_of_not_gt tooFar
    simp [mergeAfter, tooFar] at ok
    obtain ⟨suffix, mergeOk, rfl⟩ := ok
    have kept := mergeSuffix_keeps_committed termOf (committed - prefixLength)
      (localEntries.drop prefixLength) incoming suffix mergeOk
    calc
      _ = (localEntries.take prefixLength ++ localEntries.drop prefixLength).take committed := by
        simp only [List.take_append, List.length_take, Nat.min_eq_left within, kept]
      _ = _ := by rw [List.take_append_drop]

example : mergeSuffix id 0 ([1, 2, 3] : List UInt64) [1, 4] = some [1, 4] := by decide
example : mergeSuffix id 2 ([1, 2, 3] : List UInt64) [1, 4] = none := by decide
example : mergeSuffix id 2 ([1, 2, 3] : List UInt64) [1, 2] = some [1, 2, 3] := by decide

end QuorumKit.Raft
