import QuorumKit.Raft.Edit
import QuorumKit.Raft.Vote

/-!
# Receiving an append

Process the sender's term first. A follower can discover a later term
from an append whose previous entry does not match. See Raft (ATC 2014),
Figure 2, Rules for Servers and AppendEntries.
-/

namespace QuorumKit.Raft

/-- Update follower state and describe the write after an AppendEntries request.
A rejected request can still raise the term and clear the old vote. -/
def stepAppend (state : State) (term : UInt64) (log : LogView UInt64)
    (request : AppendRequest UInt64) : State × Option AppendEdit :=
  if term < state.term then
    (state, none)
  else

    -- Even a failed log check can teach us a new term. Carry that term through both
    -- outcomes.
    let next := { state with term, votedFor := if term = state.term then state.votedFor else none }
    match planAppend id log request with
    | none => (next, none)
    | some edit =>
      -- A duplicate batch can match completely inside our log. In that case our existing
      -- tip may be farther ahead.
      let appended := request.entries.length - edit.log.skip
      let updated := if appended = 0 then next else
        { next with lastLogTerm := request.entries.getLastD 0,
                    lastLogIndex := UInt64.ofNat (log.baseIndex + edit.log.keep + appended) }
      (updated, some edit)

theorem stepAppend_term_monotone (state : State) (term : UInt64) (log : LogView UInt64)
    (request : AppendRequest UInt64) : state.term ≤ (stepAppend state term log request).1.term := by
  by_cases stale : term < state.term
  · simp [stepAppend, stale]
  · have later := UInt64.not_lt.mp stale
    cases edit : planAppend id log request with
    | none => simpa [stepAppend, stale, edit] using later
    | some plan =>
      by_cases unchanged : request.entries.length - plan.log.skip = 0 <;>
        simpa [stepAppend, stale, edit, unchanged] using later

theorem stepAppend_accepts_current_term (state : State) (term : UInt64) (log : LogView UInt64)
    (request : AppendRequest UInt64) (edit : AppendEdit)
    (accepted : (stepAppend state term log request).2 = some edit) : state.term ≤ term := by
  by_cases stale : term < state.term
  · simp [stepAppend, stale] at accepted
  · exact UInt64.not_lt.mp stale

/-- After the sender passes the term check, the follower uses the planner's
edit without changing either of its counts. -/
theorem stepAppend_edit_of_current_term (state : State) (term : UInt64) (log : LogView UInt64)
    (request : AppendRequest UInt64) (current : state.term ≤ term) :
    (stepAppend state term log request).2 = planAppend id log request := by
  cases result : planAppend id log request <;> simp [stepAppend, UInt64.not_lt.mpr current, result]

/-- A rejection can change the term and vote, leaving the log tip intact. -/
theorem stepAppend_rejected_keeps_tip (state : State) (term : UInt64) (log : LogView UInt64)
    (request : AppendRequest UInt64) (rejected : (stepAppend state term log request).2 = none) :
    (stepAppend state term log request).1.lastLogTerm = state.lastLogTerm ∧
      (stepAppend state term log request).1.lastLogIndex = state.lastLogIndex := by
  by_cases stale : term < state.term
  · simp [stepAppend, stale]
  · have planned := (stepAppend_edit_of_current_term state term log request (UInt64.not_lt.mp stale)).symm.trans rejected
    simp [stepAppend, stale, planned]

theorem stepAppend_preserves_term_order (state : State) (term : UInt64) (log : LogView UInt64)
    (request : AppendRequest UInt64) (edit : AppendEdit)
    (localOrder : (log.baseTerm :: log.entries).Pairwise (· ≤ ·))
    (incomingOrder : (request.prevTerm :: request.entries).Pairwise (· ≤ ·))
    (accepted : (stepAppend state term log request).2 = some edit) :
    (log.baseTerm :: edit.log.apply log.entries request.entries).Pairwise (· ≤ ·) := by
  have current := stepAppend_accepts_current_term state term log request edit accepted
  have planned := (stepAppend_edit_of_current_term state term log request current).symm.trans accepted
  simpa using planAppend_preserves_term_order id log request edit (by simpa using localOrder)
    (by simpa using incomingOrder) planned

theorem stepAppend_preserves_vote_in_term (state : State) (term : UInt64) (log : LogView UInt64)
    (request : AppendRequest UInt64) (same : (stepAppend state term log request).1.term = state.term) :
    (stepAppend state term log request).1.votedFor = state.votedFor := by
  by_cases stale : term < state.term
  · simp [stepAppend, stale]
  · cases edit : planAppend id log request with
    | none =>
      have eq : term = state.term := by simpa [stepAppend, stale, edit] using same
      simp [stepAppend, eq, edit]
    | some plan =>
      by_cases unchanged : request.entries.length - plan.log.skip = 0
      · have eq : term = state.term := by simpa [stepAppend, stale, edit, unchanged] using same
        simp [stepAppend, eq, edit, unchanged]
      · have eq : term = state.term := by simpa [stepAppend, stale, edit, unchanged] using same
        simp [stepAppend, eq, edit, unchanged]

end QuorumKit.Raft
