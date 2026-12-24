import QuorumKit.Raft.History.Model.Grants
import QuorumKit.Raft.History.Membership.MembershipDrain
import QuorumKit.Raft.History.Membership.MembershipStorage

/-!
# Compare quorums above a shared log entry

When two logs share an entry, log matching gives them the same
configuration through that entry. Suppose the shared entry reaches both
commit boundaries and both disks keep it. From this point each suffix
still needs a majority of the same transition side. The commit
boundaries themselves can select different configurations.

The result uses log matching from the fixed-voter storage history and
separate histories of configuration writes at each leader. It does not
show that two campaigns in a changing cluster must have a shared entry
at or above their commit boundaries.
-/

namespace QuorumKit.Raft.History.MembershipLog

/-- Starting farther along the log can cross the one pending change.
In that case only data follows the new boundary. -/
theorem LeaderLog.recovered_has_side_at {snapshot log committed through cut}
    (leader : LeaderLog snapshot log committed) (afterCommit : committed ≤ through)
    (inside : through ≤ log.length) (kept : through ≤ cut) :
    (recover snapshot (log.take cut)).configuration.HasSide
      (recover snapshot (log.take through)).configuration.transitionSide := by
  have edge := (LeaderLog.commit leader afterCommit inside).recovered_has_side (cut - through)
  rwa [Nat.add_sub_of_le kept] at edge

/-- Compare two cuts at or above a common prefix that covers both
commit boundaries. Each cut needs a majority of the side selected by
that prefix. -/
theorem LeaderLog.shared_cut_quorums_intersect {snapshot logA logB committedA committedB through cutA cutB}
    (a : LeaderLog snapshot logA committedA) (b : LeaderLog snapshot logB committedB)
    (shared : logA.take through = logB.take through)
    (afterA : committedA ≤ through) (afterB : committedB ≤ through)
    (fitsA : through ≤ logA.length) (fitsB : through ≤ logB.length)
    (keptA : through ≤ cutA) (keptB : through ≤ cutB) (votesA votesB : UInt64 → Bool)
    (quorumA : hasQuorum (recover snapshot (logA.take cutA)).configuration votesA = true)
    (quorumB : hasQuorum (recover snapshot (logB.take cutB)).configuration votesB = true) :
    ∃ voter, votesA voter = true ∧ votesB voter = true := by
  -- Recover one side of each configuration at the shared cut. That gives us the common list
  -- we need to count votes.
  have sideA := a.recovered_has_side_at afterA fitsA keptA
  have sideB := b.recovered_has_side_at afterB fitsB keptB
  rw [← shared] at sideB
  obtain ⟨voter, _, matched, counted⟩ := quorums_intersect_on _ _ _ _ _ sideA sideB quorumA quorumB
  exact ⟨voter, matched, counted⟩

/-- Each disk may compact to a different snapshot before reopening.
Compare the resulting quorums through the common logical prefix. The
snapshots must use the voters from their own covered prefixes. -/
theorem LeaderLog.compacted_cut_quorums_intersect {base logA logB committedA committedB through cutA cutB imageA imageB}
    (a : LeaderLog base logA committedA) (b : LeaderLog base logB committedB)
    (shared : logA.take through = logB.take through)
    (afterA : committedA ≤ through) (afterB : committedB ≤ through)
    (keptA : through ≤ cutA) (keptB : through ≤ cutB)
    (coveredA : imageA ≤ cutA) (coveredB : imageB ≤ cutB)
    (fitsA : cutA ≤ logA.length) (fitsB : cutB ≤ logB.length)
    (votesA votesB : UInt64 → Bool)
    (quorumA : hasQuorum (recover (snapshotAt base logA imageA) ((logA.drop imageA).take (cutA - imageA))).configuration
      votesA = true)
    (quorumB : hasQuorum (recover (snapshotAt base logB imageB) ((logB.drop imageB).take (cutB - imageB))).configuration
      votesB = true) :
    ∃ voter, votesA voter = true ∧ votesB voter = true := by
  rw [recover_compacted_cut_configuration base logA coveredA fitsA] at quorumA
  rw [recover_compacted_cut_configuration base logB coveredB fitsB] at quorumB
  exact a.shared_cut_quorums_intersect b shared afterA afterB (Nat.le_trans keptA fitsA) (Nat.le_trans keptB fitsB)
    keptA keptB votesA votesB quorumA quorumB

/-- The shared voter cannot grant two candidates a vote in one term.
This uses durable grants from the campaigns, irrespective of where the
snapshots end. The common logical prefix is still a premise. -/
theorem LeaderLog.compacted_campaigns_same_candidate {base logA logB committedA committedB through cutA cutB imageA imageB}
    (a : LeaderLog base logA committedA) (b : LeaderLog base logB committedB)
    (shared : logA.take through = logB.take through)
    (afterA : committedA ≤ through) (afterB : committedB ≤ through)
    (keptA : through ≤ cutA) (keptB : through ≤ cutB)
    (coveredA : imageA ≤ cutA) (coveredB : imageB ≤ cutB)
    (fitsA : cutA ≤ logA.length) (fitsB : cutB ≤ logB.length)
    {grants : List Grant} (consistent : GrantHistory.Consistent grants) {x y : Campaign}
    (first : GrantHistory.Supported grants x) (second : GrantHistory.Supported grants y) (term : x.term = y.term)
    (wonA : elected (recover (snapshotAt base logA imageA) ((logA.drop imageA).take (cutA - imageA))).configuration x = true)
    (wonB : elected (recover (snapshotAt base logB imageB) ((logB.drop imageB).take (cutB - imageB))).configuration y = true) :
    x.candidate = y.candidate := by
  obtain ⟨voter, voteA, voteB⟩ := a.compacted_cut_quorums_intersect b shared afterA afterB keptA keptB coveredA coveredB
    fitsA fitsB x.votes.contains y.votes.contains wonA wonB
  exact GrantHistory.same_candidate consistent first second term voter voteA voteB

/-- The common entry must be on each surviving disk. A shared entry
below either commit boundary does not give this quorum comparison. -/
theorem matching_logs_quorums_intersect {voters cluster} (reached : StorageReached voters cluster)
    (decode : Entry → Option Configuration) (snapshot : Membership) (a b : Peer) (offset : Nat)
    {x y : Entry} (first : (cluster.nodes a).entries[offset]? = some x)
    (second : (cluster.nodes b).entries[offset]? = some y) (sameTerm : x.term = y.term)
    {committedA committedB cutA cutB : Nat}
    (logA : LeaderLog snapshot ((cluster.nodes a).entries.map decode) committedA)
    (logB : LeaderLog snapshot ((cluster.nodes b).entries.map decode) committedB)
    (afterA : committedA ≤ offset + 1) (afterB : committedB ≤ offset + 1)
    (keptA : offset + 1 ≤ cutA) (keptB : offset + 1 ≤ cutB)
    (votesA votesB : UInt64 → Bool)
    (quorumA : hasQuorum (through decode snapshot (cluster.nodes a).entries cutA).configuration votesA = true)
    (quorumB : hasQuorum (through decode snapshot (cluster.nodes b).entries cutB).configuration votesB = true) :
    ∃ voter, votesA voter = true ∧ votesB voter = true := by
  have fitsA : offset + 1 ≤ ((cluster.nodes a).entries.map decode).length := by
    rw [List.length_map]
    have := (List.getElem?_eq_some_iff.mp first).1
    omega
  have fitsB : offset + 1 ≤ ((cluster.nodes b).entries.map decode).length := by
    rw [List.length_map]
    have := (List.getElem?_eq_some_iff.mp second).1
    omega
  have matching := (reached.log_matching a b offset x y first second sameTerm).2
  have shared : ((cluster.nodes a).entries.map decode).take (offset + 1) =
      ((cluster.nodes b).entries.map decode).take (offset + 1) := by
    simp only [← List.map_take, matching]
  exact logA.shared_cut_quorums_intersect logB shared afterA afterB fitsA fitsB keptA keptB votesA votesB
    (by simpa only [← List.map_take, through] using quorumA)
    (by simpa only [← List.map_take, through] using quorumB)

end QuorumKit.Raft.History.MembershipLog
