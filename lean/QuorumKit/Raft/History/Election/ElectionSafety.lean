import QuorumKit.Raft.History.Model.VoteHistory

/-!
# Election safety

Two majorities of the same voter list share a voter. That voter can
choose only one candidate in a term. If two campaigns both won, the
shared vote names the leader in both campaigns.
-/

namespace QuorumKit.Raft.History

/-- Two elections in the same history and term choose the same leader.
The winners include campaigns that finished before a crash, an interrupted
append, or a term change. -/
theorem StorageReached.election_safety {voters cluster} (reached : StorageReached voters cluster)
    (a b : Campaign) (first : a ∈ cluster.winners) (second : b ∈ cluster.winners)
    (sameTerm : a.term = b.term) : a.candidate = b.candidate := by
  obtain ⟨aWon, aVotes⟩ := reached.winning_campaign_has_grants a first
  obtain ⟨bWon, bVotes⟩ := reached.winning_campaign_has_grants b second

  -- Both majorities counted this voter. Its durable vote ties the two
  -- grants to the same candidate even if the replies arrived far apart.
  obtain ⟨voter, _, aVote, bVote⟩ := Foundation.majorities_intersect voters _ _ aWon bWon
  exact GrantHistory.same_candidate reached.grants_consistent aVotes bVotes sameTerm voter aVote bVote

theorem election_safety {voters cluster} (reached : Reached voters cluster)
    (a b : Campaign) (first : a ∈ cluster.winners) (second : b ∈ cluster.winners)
    (sameTerm : a.term = b.term) : a.candidate = b.candidate :=
  reached.with_storage.election_safety a b first second sameTerm

end QuorumKit.Raft.History
