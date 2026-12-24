import QuorumKit.Raft.Replica

/-!
# Append over a log window

A host with a long log can read just the suffix an append may edit.
The window changes the base index. The request and commit indexes stay
absolute. The proofs account for the skipped prefix when translating the
edit back to the full log.
-/

namespace QuorumKit.Raft

/-- Present a suffix of the local log with a known term at its first index.
The caller can omit entries before both the previous index and commit index. -/
def logWindow {Entry : Type} (log : LogView Entry) (cut : Nat) (term : UInt64) : LogView Entry :=
  { baseIndex := log.baseIndex + cut, baseTerm := term, entries := log.entries.drop cut, committed := log.committed }

theorem termAt_window {Entry : Type} (termOf : Entry → UInt64) (log : LogView Entry)
    (cut : Nat) (term : UInt64) (index : Nat) (within : log.baseIndex + cut ≤ index)
    (boundary : termAt termOf log (log.baseIndex + cut) = some term) :
    termAt termOf (logWindow log cut term) index = termAt termOf log index := by
  have base : log.baseIndex ≤ index := by omega
  by_cases start : index = log.baseIndex + cut
  · simpa [termAt, logWindow, start] using boundary.symm
  · have pastBase : index ≠ log.baseIndex := by omega
    simp only [termAt, logWindow, Nat.not_lt_of_ge within, Nat.not_lt_of_ge base, start, pastBase, ite_false,
      List.getElem?_drop]
    have offset : cut + (index - (log.baseIndex + cut) - 1) = index - log.baseIndex - 1 := by omega
    rw [offset]

/-- The window and full log yield the same edit after counting the omitted
prefix. The commit decision uses the same absolute index in both plans. -/
theorem planAppend_window {Entry : Type} (termOf : Entry → UInt64) (log : LogView Entry)
    (cut : Nat) (term : UInt64) (request : AppendRequest Entry)
    (within : log.baseIndex + cut ≤ request.prevIndex)
    (length : cut ≤ log.entries.length)
    (boundary : termAt termOf log (log.baseIndex + cut) = some term) :
    (planAppend termOf (logWindow log cut term) request).map (fun edit =>
      { edit with log := { edit.log with keep := cut + edit.log.keep } }) = planAppend termOf log request := by
  have found := termAt_window termOf log cut term request.prevIndex within boundary
  unfold planAppend
  rw [found]
  split
  · simp only [logWindow, List.length_drop, List.drop_drop]

    -- These offsets name the same previous entry from two different bases.

    -- The two lists start at different base indexes. Measure how far each one runs before
    -- the same previous entry.
    let short := request.prevIndex - (log.baseIndex + cut)
    let full := request.prevIndex - log.baseIndex
    have offset : cut + short = full := by
      dsimp [short, full]
      omega
    have tooFar : log.entries.length - cut < short ↔ log.entries.length < full := by omega
    have committed : log.committed - (log.baseIndex + cut) - short = log.committed - log.baseIndex - full := by
      dsimp [short, full]
      omega

    -- Both versions protect the same committed entries after that point.
    dsimp [short, full] at tooFar
    simp only [tooFar]
    split
    · rfl
    · have restored (kept : Nat) : cut + (short + kept) = full + kept := by
        rw [← Nat.add_assoc, offset]
      dsimp [short, full] at offset committed restored
      simp only [offset, committed, Option.map_map, Function.comp_def, restored]
  · rfl

/-- A host that plans over a window adds the skipped entry count back
before truncating the store. The resulting cut protects the committed
prefix of the full log even when only part of the append survives. -/
theorem planAppend_window_partial_write_keeps_committed {Entry : Type} (termOf : Entry → UInt64)
    (log : LogView Entry) (cut : Nat) (term : UInt64) (request : AppendRequest Entry) (edit : AppendEdit)
    (within : log.baseIndex + cut ≤ request.prevIndex) (length : cut ≤ log.entries.length)
    (boundary : termAt termOf log (log.baseIndex + cut) = some term)
    (planned : planAppend termOf (logWindow log cut term) request = some edit) (written : Nat) :
    log.entries.take (log.committed - log.baseIndex) <+:
      log.entries.take (cut + edit.log.keep) ++ (request.entries.drop edit.log.skip).take written := by
  have full : planAppend termOf log request = some { edit with log := { edit.log with keep := cut + edit.log.keep } } := by
    rw [← planAppend_window termOf log cut term request within length boundary, planned]
    rfl
  exact planAppend_partial_write_keeps_committed termOf log request _ full written

/-- Skipping a prefix changes only the keep count. The follower makes
the same term, vote, role, commit, and log tip decisions from either view. -/
theorem receiveAppend_window (state : ReplicaState) (term : UInt64) (log : LogView UInt64)
    (cut : Nat) (baseTerm : UInt64) (request : AppendRequest UInt64)
    (within : cut = 0 ∨ log.baseIndex + cut ≤ request.prevIndex)
    (length : cut ≤ log.entries.length) (boundary : termAt id log (log.baseIndex + cut) = some baseTerm) :
    let (next, edit) := receiveAppend state term (logWindow log cut baseTerm) request
    (next, edit.map (fun edit => { edit with log := { edit.log with keep := cut + edit.log.keep } })) =
      receiveAppend state term log request := by
  rcases within with zero | within
  · subst cut
    have same : baseTerm = log.baseTerm := by simpa [termAt] using boundary.symm
    cases log
    subst baseTerm
    simp [logWindow]
  · by_cases stale : term < state.hard.term
    · simp [receiveAppend, stepAppend, stale]
    have same := planAppend_window id log cut baseTerm request within length boundary
    cases planned : planAppend id (logWindow log cut baseTerm) request with
    | none =>
      have full : planAppend id log request = none := by simpa [planned] using same.symm
      simp [receiveAppend, stepAppend, stale, planned, full]
    | some edit =>
      rw [planned] at same
      by_cases matched : request.entries.length - edit.log.skip = 0 <;>
        simp [receiveAppend, stepAppend, stale, planned, ← same, matched] <;>
        simp [logWindow, UInt64.add_assoc]

end QuorumKit.Raft
