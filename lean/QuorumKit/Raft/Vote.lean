/-!
# Voting and terms

A server votes at most once in a term. A candidate's log must be at least as
up to date as the voter's log. See Raft (ATC 2014), Figure 2 and §5.4.1.
-/

namespace QuorumKit.Raft

/-- The durable term and vote, together with the last local log position. -/
structure State where
  term : UInt64
  votedFor : Option UInt64
  lastLogTerm : UInt64
  lastLogIndex : UInt64

structure VoteRequest where
  term : UInt64
  candidate : UInt64
  lastLogTerm : UInt64
  lastLogIndex : UInt64

/-- Compare the last term first. Compare the indexes only when the terms match. -/
def logIsCurrent (state : State) (request : VoteRequest) : Prop :=
  state.lastLogTerm < request.lastLogTerm ∨
    (state.lastLogTerm = request.lastLogTerm ∧ state.lastLogIndex ≤ request.lastLogIndex)

private instance (state : State) (request : VoteRequest) : Decidable (logIsCurrent state request) :=
  inferInstanceAs (Decidable (_ ∨ _))

private def canGrant (state : State) (request : VoteRequest) (vote : Option UInt64) : Bool :=
  decide ((vote = none ∨ vote = some request.candidate) ∧ logIsCurrent state request)

/-- Check a prospective election without raising the term or reserving a
vote. See Ongaro's thesis, §9.6. -/
def preVote (state : State) (request : VoteRequest) : Bool :=
  decide (state.term ≤ request.term ∧ logIsCurrent state request)

theorem preVote_needs_current_term_and_log (state : State) (request : VoteRequest)
    (granted : preVote state request = true) : state.term ≤ request.term ∧ logIsCurrent state request :=
  of_decide_eq_true granted

/-- Handle a RequestVote on a follower. The caller persists state changes before replying. -/
def step (state : State) (request : VoteRequest) : State × Bool :=
  if request.term < state.term then
    (state, false)
  else

    -- A retry in this term encounters our recorded vote. A new term gives us a fresh ballot
    -- even if this request fails the log check.
    let vote := if request.term = state.term then state.votedFor else none
    let granted := canGrant state request vote
    let nextVote := if granted then some request.candidate else vote
    ({ state with term := request.term, votedFor := nextVote }, granted)

/-- A term and vote write leaves both parts of the log tip in place. -/
theorem step_keeps_log_tip (state : State) (request : VoteRequest) :
    (step state request).1.lastLogIndex = state.lastLogIndex ∧
      (step state request).1.lastLogTerm = state.lastLogTerm := by
  unfold step
  split <;> exact ⟨rfl, rfl⟩

theorem step_term_monotone (state : State) (request : VoteRequest) :
    state.term ≤ (step state request).1.term := by
  unfold step
  split
  · exact UInt64.le_refl _
  · rename_i notStale
    exact UInt64.not_lt.mp notStale

theorem step_grant_needs_current_term_and_log (state : State) (request : VoteRequest)
    (granted : (step state request).2 = true) : state.term ≤ request.term ∧ logIsCurrent state request := by
  by_cases stale : request.term < state.term
  · simp [step, stale] at granted
  · simp only [step, ite_eq_right stale] at granted
    exact ⟨UInt64.not_lt.mp stale, (of_decide_eq_true granted).2⟩

theorem step_grant_records_vote (state : State) (request : VoteRequest)
    (granted : (step state request).2 = true) :
    (step state request).1.term = request.term ∧
      (step state request).1.votedFor = some request.candidate := by
  by_cases stale : request.term < state.term
  · simp [step, stale] at granted
  · simp [step, stale] at granted
    simp [step, stale, granted]

/-- A rejected request cannot erase a vote. A granted request in the same
term must be for the candidate that already holds the vote. -/
theorem step_preserves_vote_in_term (state : State) (request : VoteRequest) (candidate : UInt64)
    (voted : state.votedFor = some candidate) (sameTerm : (step state request).1.term = state.term) :
    (step state request).1.votedFor = some candidate := by
  by_cases stale : request.term < state.term
  · simpa [step, stale] using voted
  · have term : request.term = state.term := by simpa [step, stale] using sameTerm
    cases granted : canGrant state request state.votedFor
    · simpa [step, term, granted] using voted
    · have eligible : state.votedFor = none ∨ state.votedFor = some request.candidate :=
        (of_decide_eq_true granted).1
      have sameCandidate : candidate = request.candidate := by simpa [voted] using eligible
      simp [step, term, granted, sameCandidate]

end QuorumKit.Raft
