import QuorumKit.ClusterHistory.Log.WriteIndexes

/-!
# Which log a request came from

A queued append comes from a past leader. A leader counting a reply
needs to know whether that request still describes its log. As long as
the campaign is live in the request's term, any work since the send can
only have extended the leader's prefix.
-/

namespace QuorumKit.ClusterHistory

/-- A queued request names the campaign and the log at the send step. -/
structure LeaderSend (voters : List Peer) (before : Cluster) (append : Append) : Prop where
  electedSender : ∃ campaign, (before.nodes append.sender).campaign = some campaign ∧
    elected (.stable voters) campaign = true
  made : ∃ prev count, (before.nodes append.sender).makeAppend append.sender append.recipient prev count = some append

private theorem append_source_step {voters before after} (facts : StepFacts voters before after)
    {append : Append} (queued : Message.append append ∈ after.network) :
    Message.append append ∈ before.network ∨ LeaderSend voters before append := by
  cases facts with
  | start _ _ _ _ =>
    rcases List.mem_append.mp queued with new | old
    · obtain ⟨_, _, eq⟩ := List.mem_map.mp new
      cases eq
    · exact Or.inl old
  | vote _ _ _ =>
    left
    unfold Cluster.handleRequest at queued
    dsimp only at queued
    split at queued <;> simpa [Cluster.sendGrant, Cluster.update] using queued
  | send sender recipient prev count packet campaign active won made =>
    simp only [List.mem_cons, Message.append.injEq] at queued
    rcases queued with rfl | old
    · obtain ⟨owner, receiver, _, _, _⟩ := Node.makeAppend_source made
      exact Or.inr ⟨⟨campaign, by simpa [owner] using active, won⟩,
        ⟨prev, count, by simpa [owner, receiver] using made⟩⟩
    · exact Or.inl old
  | receive _ _ =>
    left
    unfold Cluster.handleAppend at queued
    dsimp only at queued
    split at queued <;> simpa using queued
  | drop slot => exact Or.inl ((List.eraseIdx_sublist before.network slot).subset queued)
  | grant _ _ _ _ _ | propose _ _ _ _ | matchReply _ _ _ | commit _ _ _ _ | crash _ | restart _ | unchanged =>
    exact Or.inl queued

/-- Find the leader at the step that queued the request. -/
theorem append_follows_leader_send {voters cluster} (reached : Reached voters cluster)
    (append : Append) (queued : Message.append append ∈ cluster.network) :
    ∃ before, Reached voters before ∧ Continues voters before cluster ∧ LeaderSend voters before append := by
  induction reached with
  | initial => simp at queued
  | next prior action taken ih =>
    rcases append_source_step (step_facts taken) queued with old | new
    · obtain ⟨before, reached, later, sent⟩ := ih old
      exact ⟨before, reached, .next later action taken, sent⟩
    · exact ⟨_, prior, .next .here action taken, new⟩

/-- Find the sender state when the append entered the network. The path
from that state uses actual model steps. -/
theorem append_follows_send {voters cluster} (reached : Reached voters cluster)
    (append : Append) (queued : Message.append append ∈ cluster.network) :
    ∃ before, Reached voters before ∧ Continues voters before cluster ∧
      ∃ prev count, (before.nodes append.sender).makeAppend append.sender append.recipient prev count = some append := by
  obtain ⟨before, earlier, later, sent⟩ := append_follows_leader_send reached append queued
  exact ⟨before, earlier, later, sent.made⟩

/-- Find the original send even if replicas have stopped while writing
other appends. An interrupted write does not introduce a new packet. -/
theorem StorageReached.append_follows_leader_send {voters cluster} (reached : StorageReached voters cluster)
    (append : Append) (queued : Message.append append ∈ cluster.network) :
    ∃ before, StorageReached voters before ∧ StorageContinues voters before cluster ∧
      LeaderSend voters before append := by
  induction reached with
  | initial => simp at queued
  | next prior action taken ih =>
    rcases append_source_step (step_facts taken) queued with old | new
    · obtain ⟨before, reached, later, sent⟩ := ih old
      exact ⟨before, reached, .next later action taken, sent⟩
    · exact ⟨_, prior, .next .here action taken, new⟩
  | appendFailure _ slot disk taken ih =>
    obtain ⟨_, _, _, _, _, rfl⟩ := failAppend_result taken
    obtain ⟨before, reached, later, sent⟩ := ih queued
    exact ⟨before, reached, .appendFailure later slot disk taken, sent⟩

/-- A live leader in the request's term still has the entire log it had
at send time. A crash or failed log write ends the local campaign. The
same campaign must still be live to count the delayed reply. -/
theorem StorageReached.live_sender_extends_sent_log {voters before after} (reached : StorageReached voters before)
    (later : StorageContinues voters before after) (append : Append) (queued : Message.append append ∈ before.network)
    (sameTerm : (after.nodes append.sender).hard.term = append.term)
    (active : (after.nodes append.sender).campaign.isSome = true) :
    ∃ entries, entries <+: (before.nodes append.sender).entries ∧ entries <+: (after.nodes append.sender).entries ∧
      termAt Entry.term (commandLog entries) append.request.prevIndex = some append.request.prevTerm ∧
      ∃ count, append.request.entries = (entries.drop append.request.prevIndex).take count := by
  obtain ⟨sent, _, sinceSent, source⟩ := reached.append_follows_leader_send append queued
  obtain ⟨prev, count, made⟩ := source.made
  obtain ⟨_, _, term, boundary, batch⟩ := Node.makeAppend_source made
  let peer := append.sender
  -- All three terms lie between the term of the request and the live
  -- leader's term, which are equal. The campaign must have stayed live.
  have beforeTerm : (before.nodes peer).hard.term = (sent.nodes peer).hard.term :=
    UInt64.le_antisymm ((sameTerm.trans term) ▸ later.term_monotone peer) (sinceSent.term_monotone peer)
  have ⟨live, forward⟩ := later.campaign_grows_prefix peer ((sameTerm.trans term).trans beforeTerm.symm) active
  have ⟨_, original⟩ := sinceSent.campaign_grows_prefix peer beforeTerm live
  exact ⟨(sent.nodes peer).entries, original, original.trans forward, boundary, count, batch⟩

theorem live_sender_extends_sent_log {voters before after} (reached : Reached voters before)
    (later : Continues voters before after) (append : Append) (queued : Message.append append ∈ before.network)
    (sameTerm : (after.nodes append.sender).hard.term = append.term)
    (active : (after.nodes append.sender).campaign.isSome = true) :
    ∃ entries, entries <+: (before.nodes append.sender).entries ∧ entries <+: (after.nodes append.sender).entries ∧
      termAt Entry.term (commandLog entries) append.request.prevIndex = some append.request.prevTerm ∧
      ∃ count, append.request.entries = (entries.drop append.request.prevIndex).take count :=
  reached.with_storage.live_sender_extends_sent_log later.with_storage append queued sameTerm active

end QuorumKit.ClusterHistory
