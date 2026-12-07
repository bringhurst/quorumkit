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

/-- Look up the log term at an absolute index, including the snapshot boundary. -/
def termAt {Entry : Type} (termOf : Entry → UInt64) (log : LogView Entry)
    (index : Nat) : Option UInt64 :=
  if index < log.baseIndex then
    none
  else if index = log.baseIndex then
    some log.baseTerm
  else
    log.entries[index - log.baseIndex - 1]?.map termOf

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

theorem appendLog_commit_monotone {Entry : Type} (termOf : Entry → UInt64)
    (log next : LogView Entry) (request : AppendRequest Entry)
    (ok : appendLog termOf log request = some next) : log.committed ≤ next.committed := by
  by_cases matched : termAt termOf log request.prevIndex = some request.prevTerm
  · simp [appendLog, matched] at ok
    obtain ⟨_, _, rfl⟩ := ok
    exact Nat.le_max_left ..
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
