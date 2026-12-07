import QuorumKit.ClusterHistory.Election.Winners
import QuorumKit.ClusterHistory.Model.VoteFreshness
import QuorumKit.ClusterHistory.Replication.PrefixPreservation

/-!
# A voter keeps the prefix until its vote

A voter that wrote the prefix in a lower term can only grant in the
later term after that write. Before it grants, an append from the old
writer agrees with the prefix. Appends from intervening leaders must
also agree. The later campaign cannot send before the grant it needs
to win, and higher terms cannot edit the disk before a lower-term vote.
-/

namespace QuorumKit.ClusterHistory

/-- Each intervening leader sends from a log that has the prefix. A
proof by term will establish this for all sends on the run. -/
def EarlierSendsKeep (voters : List Peer) (last : Cluster) (write : Proposal) (term : UInt64) : Prop :=
  ∀ atSend, Reached voters atSend → Continues voters atSend last → ∀ append, LeaderSend voters atSend append →
    write.entry.term < append.term → append.term < term →
    write.prior ++ [write.entry] <+: (atSend.nodes append.sender).entries

private theorem keeps_update {cluster : Cluster} {peer voter : Peer} {node : Node} {entries : List Entry}
    (old : entries <+: (cluster.nodes voter).entries) (saved : voter = peer → entries <+: node.entries) :
    entries <+: ((cluster.update peer node).nodes voter).entries := by
  by_cases equal : voter = peer
  · simpa [Cluster.update, equal] using saved equal
  · simpa [Cluster.update, equal] using old

private theorem voter_keeps_prefix {voters written beforeVote last} (reached : Reached voters written)
    (path : Continues voters written beforeVote) (later : Continues voters beforeVote last)
    (write : Proposal) (recorded : write ∈ written.proposals) (voter : Peer) (term : UInt64)
    (copied : write.prior ++ [write.entry] <+: (written.nodes voter).entries)
    (atWrite : (written.nodes voter).hard.term = write.entry.term)
    (beforeGrant : (beforeVote.nodes voter).hard.term ≤ term)
    (notWon : ∀ c ∈ beforeVote.winners, c.term ≠ term)
    (earlierSends : EarlierSendsKeep voters last write term) :
    write.prior ++ [write.entry] <+: (beforeVote.nodes voter).entries := by
  induction path with
  | here => exact copied
  | @next before after prior action taken ih =>
    have next := Continues.next (voters := voters) .here action taken
    have past := prior.reached reached
    have had := ih (next.trans later) (UInt64.le_trans (term_monotone next voter) beforeGrant)
      (fun c member => notWon c (winner_stays_in_history next member))
    cases step_facts taken <;> try exact had
    case start peer hard c _ =>
      by_cases same : voter = peer <;> simpa [Cluster.start, Cluster.saveCampaign, Cluster.update, same] using had
    case vote peer request _ =>
      unfold Cluster.handleRequest
      dsimp only
      split <;> exact keeps_update had (by intro same; simpa only [same] using had)
    case grant grant c _ _ _ =>
      exact keeps_update had (by intro same; simpa only [same] using had)
    case propose peer command node wrote =>
      apply keeps_update had
      intro same
      rw [(Node.propose_writes_command wrote).1, ← same]
      exact had.trans (List.prefix_append _ _)
    case matchReply append _ _ => exact keeps_update had (by intro same; simpa [same, Node.recordMatch] using had)
    case commit peer _ _ _ | crash peer | restart peer =>
      exact keeps_update had (by intro same; simpa [same, Node.afterCrash] using had)
    case receive append queued =>
      by_cases same : voter = append.recipient
      · subst voter
        -- Only an accepted append can alter the log. Its term is at
        -- least the term of the write and at most the term at the vote.
        cases planned : ((before.nodes append.recipient).planReceive append).2 with
        | none => simpa [Cluster.handleAppend, Cluster.update, Node.receiveAppend, planned] using had
        | some edit =>
          have diskTerm := Node.receiveAppend_accepted_term planned
          have atLeast := UInt64.le_trans (term_monotone prior append.recipient)
            ((before.nodes append.recipient).receiveAppend_preserves_vote append).1
          have older : write.entry.term ≤ append.term := by simpa only [atWrite, diskTerm] using atLeast
          have newer : append.term ≤ term := by simpa [Cluster.handleAppend, Cluster.update, diskTerm] using beforeGrant
          have member := proposal_stays_in_history prior recorded
          by_cases equal : append.term = write.entry.term
          · exact same_term_append_keeps_proposal past queued write member equal had

          obtain ⟨sent, atSend, sinceSend, source⟩ := append_follows_leader_send past append queued
          obtain ⟨prev, count, made⟩ := source.made
          have strictlyEarlier : append.term < term := by
            apply UInt64.lt_of_le_of_ne newer
            intro voteTerm
            obtain ⟨c, active, won⟩ := source.electedSender
            obtain ⟨_, termOfCampaign, electedAtSend⟩ := active_campaign_identity atSend append.sender c active
            have sentTerm := (Node.makeAppend_source made).2.2.1
            exact notWon c (winner_stays_in_history (sinceSend.trans next) (electedAtSend won))
              (termOfCampaign.trans (sentTerm.symm.trans voteTerm))
          have compatible := earlierSends sent atSend (sinceSend.trans (next.trans later)) append source
            (UInt64.lt_of_le_of_ne older (Ne.symm equal)) strictlyEarlier
          exact append_keeps_comparable_prefix atSend sinceSend made had (Or.inl compatible)
      · simpa [Cluster.handleAppend, Cluster.update, same] using had

/-- The first step that writes the vote and its place on the path to
this state. The winning campaign did not have authority before it. -/
structure PrefixVote (voters : List Peer) (last : Cluster) (campaign : Campaign) (voter : Peer)
    (write : Proposal) (started before voted : Cluster) : Prop where
  reached : Reached voters before
  taken : ∃ action, step voters before action = some voted
  later : Continues voters voted last
  pending : campaign ∉ before.winners
  compared : ComparedGrant voters ⟨voter, campaign.term, campaign.candidate⟩ started voted
  kept : write.prior ++ [write.entry] <+: (voted.nodes voter).entries

/-- A voter from both majorities keeps the written prefix until the
vote used by the later campaign. The old leader can count the voter's
reply and record the commit after this vote. The write itself still
precedes the vote because the voter cannot go back to an older term. -/
theorem shared_voter_keeps_prefix {voters written last} (reached : Reached voters written)
    (path : Continues voters written last) (write : Proposal) (recorded : write ∈ written.proposals)
    (voter : Peer) (campaign : Campaign) (won : campaign ∈ last.winners) (counted : voter ∈ campaign.votes)
    (copied : write.prior ++ [write.entry] <+: (written.nodes voter).entries)
    (atWrite : (written.nodes voter).hard.term = write.entry.term) (laterTerm : write.entry.term < campaign.term)
    (earlierSends : EarlierSendsKeep voters last write campaign.term) :
    ∃ started before voted, PrefixVote voters last campaign voter write started before voted := by
  let grant : Grant := ⟨voter, campaign.term, campaign.candidate⟩
  have final := path.reached reached
  have cast := (winning_campaign_has_grants final campaign won).2 voter counted
  have absent : grant ∉ written.grants := by
    intro had
    have term := grant_term_le_disk reached had
    exact UInt64.not_lt.mpr (atWrite ▸ term) laterTerm
  obtain ⟨before, voted, started, action, beforeVote, taken, afterVote, notYet, compared, kept⟩ :=
    grant_follows_comparison_after reached path absent cast

  have thenReached := beforeVote.reached reached
  have rest := (Continues.next .here action taken).trans afterVote
  have noWinner : ∀ c ∈ before.winners, c.term ≠ campaign.term := by
    intro c member same
    have identical := winning_campaign_unique final c campaign (winner_stays_in_history rest member) won same
    subst c
    exact notYet ((winning_campaign_has_grants thenReached campaign member).2 voter counted)
  have upper := term_monotone (Continues.next .here action taken) voter
  have updated : (voted.nodes voter).hard.term = campaign.term := compared.voterTerm
  rw [updated] at upper
  have preserved := voter_keeps_prefix reached beforeVote rest write recorded voter campaign.term copied atWrite
    upper noWinner earlierSends
  exact ⟨started, before, voted, thenReached, ⟨action, taken⟩, afterVote,
    fun present => noWinner campaign present rfl, compared, kept.symm ▸ preserved⟩

end QuorumKit.ClusterHistory
