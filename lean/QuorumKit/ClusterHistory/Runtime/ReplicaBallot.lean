import QuorumKit.ClusterHistory.Model.Grants
import QuorumKit.ClusterHistory.Runtime.VoteStorage

/-!
# Count votes on the replica ballot

The replica keeps the voters that a campaign started with. This remains
its election ballot after the campaign wins. Later configuration entries
can change the voters used for replication and commit.

A reply can change this ballot only by adding the reply's voter. The
host must pair a positive reply with a durable grant to this candidate
in this term. Under that premise the votes in the result are backed by
the grant history. This proof does not trace the host's request tokens.
-/

namespace QuorumKit.ClusterHistory.GrantHistory

/-- Each positive reply that could add a vote names a grant from that
voter in the same term for the candidate that sent the request. -/
theorem receive_reply_supported {grants : List Grant} (state : ReplicaState) (reply : VoteReply)
    (before : ∀ configuration campaign, state.role.ballot = some (configuration, campaign) → Supported grants campaign)
    (paired : ∀ configuration campaign, state.role = .candidate configuration campaign →
      reply.requestTerm = campaign.term → reply.term = campaign.term → reply.granted = true →
      (⟨reply.peer, campaign.term, campaign.candidate⟩ : Grant) ∈ grants)
    {configuration campaign} (after : (receiveVoteReply state reply).role.ballot = some (configuration, campaign)) :
    Supported grants campaign := by
  rcases receiveVoteReply_ballot state reply with same | gone | ⟨oldConfiguration, old, active, counted⟩
  · exact before configuration campaign (same.symm.trans after)
  · rw [gone] at after
    contradiction
  · rw [counted] at after
    obtain ⟨_, rfl⟩ := Prod.mk.inj (Option.some.inj after)
    have prior := before oldConfiguration old (by simp [active, Role.ballot])
    unfold recordGrant
    split
    · rename_i accepted
      intro voter member
      rcases List.mem_cons.mp member with rfl | earlier
      · exact paired oldConfiguration old active accepted.1 accepted.2.1 accepted.2.2.1
      · exact prior voter earlier
    · exact prior

/-- Deliver a grant that the storage model put on the network. The
transport routes it back to the candidate that requested the vote. -/
theorem receive_published_grant {cluster after slot write grant} (state : ReplicaState)
    (taken : deliverVote cluster slot write = some after)
    (sent : after.network = .grant grant :: cluster.network)
    (before : ∀ configuration campaign, state.role.ballot = some (configuration, campaign) →
      Supported cluster.grants campaign)
    (owner : ∀ configuration campaign, state.role = .candidate configuration campaign →
      campaign.candidate = grant.candidate)
    {configuration campaign}
    (ballot : (receiveVoteReply state ⟨grant.voter, grant.term, grant.term, true⟩).role.ballot =
      some (configuration, campaign)) : Supported after.grants campaign := by
  obtain ⟨_, _, recorded, _, _⟩ := delivered_grant_was_synced taken sent
  rw [recorded]
  apply receive_reply_supported state _ _ _ ballot
  · intro voters active same
    exact supported_cons grant (before voters active same)
  · intro voters active started term _ _
    cases grant
    simp_all [owner voters active started]

end QuorumKit.ClusterHistory.GrantHistory
