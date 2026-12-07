import QuorumKit.ClusterHistory.Model.VoteHistory

/-!
# Election safety

Two majorities of the same voter list share a voter. That voter can
choose only one candidate in a term. If two campaigns both won, the
shared vote names the leader in both campaigns.
-/

namespace QuorumKit.ClusterHistory

/-- Two elections in the same history and term choose the same leader.
The winners include campaigns that finished before a crash or term change. -/
theorem election_safety {voters cluster} (reached : Reached voters cluster)
    (a b : Campaign) (first : a ∈ cluster.winners) (second : b ∈ cluster.winners)
    (sameTerm : a.term = b.term) : a.candidate = b.candidate := by
  obtain ⟨aWon, aVotes⟩ := winning_campaign_has_grants reached a first
  obtain ⟨bWon, bVotes⟩ := winning_campaign_has_grants reached b second

  -- Both majorities counted this voter. Its durable vote ties the two
  -- grants to the same candidate even if the replies arrived far apart.
  obtain ⟨voter, _, aVote, bVote⟩ := majorities_intersect voters _ _ aWon bWon
  exact one_candidate_per_vote reached _ _ (aVotes voter (List.contains_iff_mem.mp aVote))
    (bVotes voter (List.contains_iff_mem.mp bVote)) rfl sameTerm

end QuorumKit.ClusterHistory
