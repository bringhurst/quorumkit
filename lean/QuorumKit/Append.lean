import QuorumKit.Log

/-!
# AppendEntries specification

Check the index and term that precede the new entries. A successful RPC
can move commit through the last entry it matched. See Raft (ATC 2014),
Figure 2 and §5.3. `Edit.lean` turns this reference merge into an edit plan.
-/

namespace QuorumKit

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

/-- Update the log for a request from a leader in the current term. Count only
entries that this request matched when advancing the follower's commit index. -/
def appendLog {Entry : Type} (termOf : Entry → UInt64) (log : LogView Entry)
    (request : AppendRequest Entry) : Option (LogView Entry) :=
  if termAt termOf log request.prevIndex = some request.prevTerm then
    let prefixLength := request.prevIndex - log.baseIndex
    let committedCount := log.committed - log.baseIndex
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

end QuorumKit
