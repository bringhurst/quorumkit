import QuorumKit.ClusterHistory.Runtime.MembershipDrain
import QuorumKit.Native

/-!
# Move the configuration boundary with a native commit

The driver gives the core the terms after its commit index and each
peer's match index. The core returns an index in that same window.
Use that result to move the commit boundary in the configuration log.
The window must contain exactly the slots after the boundary. This
model assumes the host read those terms and matches from the driver.
-/

namespace QuorumKit.ClusterHistory.MembershipLog

/-- Commit counts slots past the snapshot. The native result counts
from the start of the log, so subtract the snapshot's covered index. -/
theorem LeaderLog.advance_native {snapshot log committed} (reached : LeaderLog snapshot log committed)
    (leader : ReplicaState) (base : UInt64) (terms peers indexes : Array UInt64)
    (atCommit : base.toNat = snapshot.index + committed)
    (covers : terms.size = log.length - committed)
    (fits : snapshot.index + log.length < UInt64.size) :
    let index := (Native.commit leader base terms peers indexes).toNat
    LeaderLog snapshot log (index - snapshot.index) ∧ snapshot.index + (index - snapshot.index) = index := by
  obtain ⟨shared, tail, splitLog, size, _⟩ := reached.pending
  have onDisk : committed ≤ log.length := by rw [splitLog, List.length_append, size]; omega
  have windowEnd : base.toNat + terms.size = snapshot.index + log.length := by omega
  obtain ⟨_, lower, upper⟩ := Native.commit_spec leader base terms peers indexes (windowEnd ▸ fits)
  dsimp only at lower upper ⊢
  exact ⟨.commit reached (by omega) (by omega), by omega⟩

/-- Apply the same-side quorum comparison to an advance returned through
C. The matched index comes from the arrays passed to the export. -/
theorem LeaderLog.native_commit_intersects_recovered_election {a b logA logB committedA committedB}
    (leaderLog : LeaderLog a logA committedA) (campaignLog : LeaderLog b logB committedB)
    (shared : (recover a (logA.take committedA)).configuration = (recover b (logB.take committedB)).configuration)
    (leader : ReplicaState) (active : activeMembership leader = some (recover a logA))
    (base : UInt64) (terms peers indexes : Array UInt64) (atCommit : base.toNat = a.index + committedA)
    (fits : base.toNat + terms.size < UInt64.size)
    (advanced : base.toNat < (Native.commit leader base terms peers indexes).toNat)
    (keep : Nat) (campaign : Campaign)
    (won : elected (recover b (logB.take (committedB + keep))).configuration campaign = true) :
    ∃ voter, (Native.commit leader base terms peers indexes).toNat ≤ Native.commitMatches peers indexes voter ∧
      campaign.votes.contains voter = true := by
  have selected := (Native.commit_spec leader base terms peers indexes fits).1
  rw [selected, atCommit] at advanced ⊢
  exact leaderLog.commit_intersects_recovered_election campaignLog shared leader active
    (Native.commitMatches peers indexes) (Native.commitEntries base terms) advanced keep campaign won

end QuorumKit.ClusterHistory.MembershipLog
