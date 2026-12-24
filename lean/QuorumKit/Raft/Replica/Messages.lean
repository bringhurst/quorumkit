import QuorumKit.Raft.Replica.State
import QuorumKit.Raft.Follower

/-!
# Can a candidate reject an append and still step down?

B is campaigning in term 8. A sends an append for term 8 with a previous
entry B lacks. B rejects the edit and follows A. Find the two decisions
in `stepAppend` and `receiveAppend`, then try a request from term 7.

See Figure 2 of the [Raft paper](https://raft.github.io/raft.pdf),
under AppendEntries and Candidates.
-/

namespace QuorumKit.Raft

def receiveVote (state : ReplicaState) (request : VoteRequest) : ReplicaState × Bool :=
  let (hard, granted) := step state.hard request

  -- Learning a higher term ends a campaign even when the candidate's log is too short to
  -- earn our vote.
  let updated := if state.hard.term < hard.term then { hard, role := .follower } else { state with hard }
  (updated, granted)

def receiveAppend (state : ReplicaState) (term : UInt64) (log : LogView UInt64)
    (request : AppendRequest UInt64) : ReplicaState × Option AppendEdit :=
  let (hard, edit) := stepAppend state.hard term log request

  -- The sender's term decides our role. The log comparison decides the edit.
  let updated := if term < state.hard.term then state else { hard, role := .follower }
  (updated, edit)

theorem receiveAppend_follows (state : ReplicaState) (term : UInt64) (log : LogView UInt64)
    (request : AppendRequest UInt64) (current : state.hard.term ≤ term) :
    (receiveAppend state term log request).1.role = .follower := by
  simp [receiveAppend, UInt64.not_lt.mpr current]

end QuorumKit.Raft
