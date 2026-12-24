import QuorumKit.Raft.Commit

/-!
# Retry after a rejected append

The retry index selects the next request. It is not a match index. Use
an available hint to move the probe back, and never probe behind a prefix
the leader has already counted. Zero means a hint is missing.
-/

namespace QuorumKit.Raft

def appendRetryIndex (next matched followerNext conflictNext : Nat) : Nat :=
  -- Zero means the follower gave us no hint. Even the best hint must leave the next probe
  -- above the last confirmed match.
  let cap hint := if hint = 0 then next else hint
  max (matched + 1) (min (next - 1) (min (cap followerNext) (cap conflictNext)))

theorem appendRetryIndex_past_match (next matched followerNext conflictNext : Nat) :
    matched < appendRetryIndex next matched followerNext conflictNext := by
  simp only [appendRetryIndex]
  omega

/-- A retry never moves the probe forward. It backs up unless the probe
already starts just past the confirmed prefix. -/
theorem appendRetryIndex_backtracks {next matched : Nat} (ahead : matched < next)
    (followerNext conflictNext : Nat) : appendRetryIndex next matched followerNext conflictNext ≤ next := by
  simp only [appendRetryIndex]
  omega

theorem appendRetryIndex_decreases {next matched : Nat} (room : matched + 1 < next)
    (followerNext conflictNext : Nat) : appendRetryIndex next matched followerNext conflictNext < next := by
  simp only [appendRetryIndex]
  omega

theorem appendRetryIndex_without_conflict (next matched followerNext : Nat) :
    appendRetryIndex next matched followerNext 0 =
      max (matched + 1) (min (next - 1) (if followerNext = 0 then next else followerNext)) := by
  simp only [appendRetryIndex, ite_true]
  omega

/-- The follower's hints do not become inputs to the commit calculation.
Only a successful append may update the matched prefix. -/
structure AppendProgress where
  next : Nat
  matched : Nat
  confirmed : Bool
  lastAck : Nat

def AppendProgress.reject (progress : AppendProgress) (followerNext conflictNext : Nat) : AppendProgress :=
  { progress with next := appendRetryIndex progress.next progress.matched followerNext conflictNext }

theorem AppendProgress.reject_keeps_match (progress : AppendProgress) (followerNext conflictNext : Nat) :
    let after := progress.reject followerNext conflictNext
    after.matched = progress.matched ∧ after.confirmed = progress.confirmed ∧ after.lastAck = progress.lastAck :=
  ⟨rfl, rfl, rfl⟩

def AppendProgress.rejectPeer (peers : UInt64 → AppendProgress) (peer : UInt64) (followerNext conflictNext : Nat) :
    UInt64 → AppendProgress :=
  fun voter => if voter = peer then (peers voter).reject followerNext conflictNext else peers voter

/-- Neither hint changes the quorum commit calculation. A later probe
has to pass the ordinary append checks before its reply can count. -/
theorem AppendProgress.rejectPeer_keeps_commit (peers : UInt64 → AppendProgress) (peer : UInt64)
    (followerNext conflictNext : Nat) (voters : Configuration) (term : UInt64) :
    leaderCommit voters (fun voter => (rejectPeer peers peer followerNext conflictNext voter).matched) term =
      leaderCommit voters (fun voter => (peers voter).matched) term := by
  congr 1
  funext voter
  simp only [rejectPeer]
  split <;> rfl

end QuorumKit.Raft
