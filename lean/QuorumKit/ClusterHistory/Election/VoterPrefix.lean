import QuorumKit.ClusterHistory.Election.Winners
import QuorumKit.ClusterHistory.Model.VoteFreshness
import QuorumKit.ClusterHistory.Runtime.AppendStorage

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
  ∀ atSend, StorageReached voters atSend → StorageContinues voters atSend last → ∀ append,
    LeaderSend voters atSend append →
    write.entry.term < append.term → append.term < term →
    write.prior ++ [write.entry] <+: (atSend.nodes append.sender).entries

private theorem keeps_update {cluster : Cluster} {peer voter : Peer} {node : Node} {entries : List Entry}
    (old : entries <+: (cluster.nodes voter).entries) (saved : voter = peer → entries <+: node.entries) :
    entries <+: ((cluster.update peer node).nodes voter).entries := by
  by_cases equal : voter = peer
  · simpa [Cluster.update, equal] using saved equal
  · simpa [Cluster.update, equal] using old

private theorem comparable_before_vote {voters before after last append} (reached : StorageReached voters before)
    (next : StorageContinues voters before after) (later : StorageContinues voters after last)
    (queued : Message.append append ∈ before.network) (write : Proposal) (member : write ∈ before.proposals)
    (term : UInt64) (lower : write.entry.term ≤ append.term) (upper : append.term ≤ term)
    (notWon : ∀ c ∈ after.winners, c.term ≠ term) (earlierSends : EarlierSendsKeep voters last write term) :
    ∃ atSend, StorageReached voters atSend ∧ StorageContinues voters atSend before ∧
      (∃ prev count, (atSend.nodes append.sender).makeAppend append.sender append.recipient prev count = some append) ∧
      (write.prior ++ [write.entry] <+: (atSend.nodes append.sender).entries ∨
        (atSend.nodes append.sender).entries <+: write.prior ++ [write.entry]) := by
  by_cases same : append.term = write.entry.term
  · exact reached.same_term_send_comparable_proposal queued write member same
  obtain ⟨sent, atSend, sinceSend, source⟩ := reached.append_follows_leader_send append queued
  obtain ⟨prev, count, made⟩ := source.made
  have strictlyEarlier : append.term < term := by
    apply UInt64.lt_of_le_of_ne upper
    intro voteTerm
    obtain ⟨c, active, won⟩ := source.electedSender
    obtain ⟨_, termOfCampaign, electedAtSend⟩ := atSend.active_campaign_identity append.sender c active
    have sentTerm := (Node.makeAppend_source made).2.2.1
    exact notWon c ((sinceSend.trans next).winner_stays_in_history (electedAtSend won))
      (termOfCampaign.trans (sentTerm.symm.trans voteTerm))
  have compatible := earlierSends sent atSend (sinceSend.trans (next.trans later)) append source
    (UInt64.lt_of_le_of_ne lower (Ne.symm same)) strictlyEarlier
  exact ⟨sent, atSend, sinceSend, ⟨prev, count, made⟩, Or.inl compatible⟩

private theorem voter_keeps_prefix {voters written beforeVote last} (reached : StorageReached voters written)
    (path : StorageContinues voters written beforeVote) (later : StorageContinues voters beforeVote last)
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
    have next := StorageContinues.next (voters := voters) .here action taken
    have past := prior.reached reached
    have had := ih (next.trans later) (UInt64.le_trans (next.term_monotone voter) beforeGrant)
      (fun c member => notWon c (next.winner_stays_in_history member))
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
          have atLeast := UInt64.le_trans (prior.term_monotone append.recipient)
            ((before.nodes append.recipient).receiveAppend_preserves_vote append).1
          have older : write.entry.term ≤ append.term := by simpa only [atWrite, diskTerm] using atLeast
          have newer : append.term ≤ term := by simpa [Cluster.handleAppend, Cluster.update, diskTerm] using beforeGrant
          obtain ⟨_, atSend, sinceSend, ⟨_, _, made⟩, compatible⟩ := comparable_before_vote past next later queued
            write (prior.proposal_stays_in_history recorded) term older newer notWon earlierSends
          exact atSend.append_keeps_comparable_prefix sinceSend made had compatible
      · simpa [Cluster.handleAppend, Cluster.update, same] using had
  | @appendFailure before after prior slot disk taken ih =>
    have next := StorageContinues.appendFailure (voters := voters) .here slot disk taken
    have past := prior.reached reached
    have had := ih (next.trans later) (UInt64.le_trans (next.term_monotone voter) beforeGrant)
      (fun c member => notWon c (next.winner_stays_in_history member))
    obtain ⟨append, stopped, queued, _, failed, updated⟩ := failAppend_result taken
    apply updated ▸ keeps_update had ?_
    intro same
    subst voter
    rcases failed_append_preserves_log_or_sets_term failed with unchanged | diskTerm
    · exact unchanged.symm ▸ had
    have atLeast := UInt64.le_trans (prior.term_monotone append.recipient) (failed_append_preserves_vote failed).1
    have older : write.entry.term ≤ append.term := by simpa only [atWrite, diskTerm] using atLeast
    have newer : append.term ≤ term := by simpa [updated, Cluster.update, diskTerm] using beforeGrant
    obtain ⟨_, _, _, ⟨_, _, made⟩, compatible⟩ := comparable_before_vote past next later (List.mem_of_getElem? queued)
      write (prior.proposal_stays_in_history recorded) term older newer notWon earlierSends
    exact failed_append_keeps_shared_prefix made had compatible failed

/-- The first step that writes the vote and its place on the path to
this state. The winning campaign did not have authority before it. -/
structure PrefixVote (voters : List Peer) (last : Cluster) (campaign : Campaign) (voter : Peer)
    (write : Proposal) (started before voted : Cluster) : Prop where
  reached : StorageReached voters before
  taken : ∃ action, step voters before action = some voted
  later : StorageContinues voters voted last
  pending : campaign ∉ before.winners
  compared : StorageComparedGrant voters ⟨voter, campaign.term, campaign.candidate⟩ started voted
  kept : write.prior ++ [write.entry] <+: (voted.nodes voter).entries

/-- A voter from both majorities keeps the written prefix until the
vote used by the later campaign. The old leader can count the voter's
reply and record the commit after this vote. The write itself still
precedes the vote because the voter cannot go back to an older term. -/
theorem shared_voter_keeps_prefix {voters written last} (reached : StorageReached voters written)
    (path : StorageContinues voters written last) (write : Proposal) (recorded : write ∈ written.proposals)
    (voter : Peer) (campaign : Campaign) (won : campaign ∈ last.winners) (counted : voter ∈ campaign.votes)
    (copied : write.prior ++ [write.entry] <+: (written.nodes voter).entries)
    (atWrite : (written.nodes voter).hard.term = write.entry.term) (laterTerm : write.entry.term < campaign.term)
    (earlierSends : EarlierSendsKeep voters last write campaign.term) :
    ∃ started before voted, PrefixVote voters last campaign voter write started before voted := by
  let grant : Grant := ⟨voter, campaign.term, campaign.candidate⟩
  have final := path.reached reached
  have cast := (final.winning_campaign_has_grants campaign won).2 voter counted
  have absent : grant ∉ written.grants := by
    intro had
    have term := reached.grant_term_le_disk had
    exact UInt64.not_lt.mpr (atWrite ▸ term) laterTerm
  obtain ⟨before, voted, started, action, beforeVote, taken, afterVote, notYet, compared, kept⟩ :=
    path.grant_follows_comparison_after reached absent cast

  have thenReached := beforeVote.reached reached
  have rest := (StorageContinues.next .here action taken).trans afterVote
  have noWinner : ∀ c ∈ before.winners, c.term ≠ campaign.term := by
    intro c member same
    have identical := final.winning_campaign_unique c campaign (rest.winner_stays_in_history member) won same
    subst c
    exact notYet ((thenReached.winning_campaign_has_grants campaign member).2 voter counted)
  have upper := (StorageContinues.next .here action taken).term_monotone voter
  have updated : (voted.nodes voter).hard.term = campaign.term := compared.voterTerm
  rw [updated] at upper
  have preserved := voter_keeps_prefix reached beforeVote rest write recorded voter campaign.term copied atWrite
    upper noWinner earlierSends
  exact ⟨started, before, voted, thenReached, ⟨action, taken⟩, afterVote,
    fun present => noWinner campaign present rfl, compared, kept.symm ▸ preserved⟩

end QuorumKit.ClusterHistory
