import QuorumKit.ClusterHistory.Log.Provenance
import QuorumKit.ClusterHistory.Replication.AppendSource

/-!
# Appends in the term that wrote the prefix

A follower may receive a batch from the leader that originally wrote
its prefix. If the request was sent after that write, the sender still
had the prefix. If the request was sent before the write, the sender's
log was an initial part of the prefix. A replay cannot undo the write
in either case, even after the receiver has restarted.
-/

namespace QuorumKit.ClusterHistory

/-- Election safety identifies the sender of a same-term append with
the writer. In that campaign the log can only grow. The log at send
time either contains the proposal or is a prefix of it. -/
theorem StorageReached.same_term_send_comparable_proposal {voters before append} (reached : StorageReached voters before)
    (queued : Message.append append ∈ before.network) (write : Proposal) (member : write ∈ before.proposals)
    (sameTerm : append.term = write.entry.term) :
    ∃ sent, StorageReached voters sent ∧ StorageContinues voters sent before ∧
      (∃ prev count, (sent.nodes append.sender).makeAppend append.sender append.recipient prev count = some append) ∧
      (write.prior ++ [write.entry] <+: (sent.nodes append.sender).entries ∨
        (sent.nodes append.sender).entries <+: write.prior ++ [write.entry]) := by
  obtain ⟨sent, earlier, later, source⟩ := reached.append_follows_leader_send append queued
  obtain ⟨campaign, active, won⟩ := source.electedSender
  obtain ⟨prev, count, made⟩ := source.made
  obtain ⟨_, _, sentTerm, _, _⟩ := Node.makeAppend_source made
  obtain ⟨sender, campaignTerm, electedAtSend⟩ := earlier.active_campaign_identity append.sender campaign active
  obtain ⟨writer, electedAtWrite, writeTerm, author⟩ := reached.proposal_has_elected_writer write member
  have term := sentTerm.symm.trans sameTerm
  have sameWriter := reached.election_safety campaign writer (later.winner_stays_in_history (electedAtSend won))
    electedAtWrite (campaignTerm.trans (term.trans writeTerm.symm))
  have owner := sender.symm.trans (sameWriter.trans author)

  refine ⟨sent, earlier, later, ⟨prev, count, made⟩, ?_⟩
  by_cases present : write ∈ sent.proposals
  · -- The sender had already written the entry when it queued the batch.
    left
    rw [owner]
    apply earlier.proposal_prefix_at_live_campaign write present
    · simpa only [← owner] using term.symm
    · simp [← owner, active]
  · -- The write happened later. The log at send time was already a
    -- prefix of the log that the writer extended with the new command.
    right
    obtain ⟨_, path, _, atTerm, ⟨_, live, _⟩, base⟩ := later.proposal_follows_write present member
    rw [owner] at term ⊢
    have grows := (path.campaign_grows_prefix write.leader (atTerm.trans term.symm) (by simp [live])).2
    rw [base] at grows
    exact grows.trans (List.prefix_append _ _)

/-- A same-term replay preserves a proposal already on the receiver's disk. -/
theorem StorageReached.same_term_append_keeps_proposal {voters before append} (reached : StorageReached voters before)
    (queued : Message.append append ∈ before.network) (write : Proposal) (member : write ∈ before.proposals)
    (sameTerm : append.term = write.entry.term)
    (localHas : write.prior ++ [write.entry] <+: (before.nodes append.recipient).entries) :
    write.prior ++ [write.entry] <+: ((before.handleAppend append).nodes append.recipient).entries := by
  obtain ⟨_, earlier, later, ⟨_, _, made⟩, compatible⟩ :=
    reached.same_term_send_comparable_proposal queued write member sameTerm
  exact earlier.append_keeps_comparable_prefix later made localHas compatible

theorem same_term_append_keeps_proposal {voters before append} (reached : Reached voters before)
    (queued : Message.append append ∈ before.network) (write : Proposal) (member : write ∈ before.proposals)
    (sameTerm : append.term = write.entry.term)
    (localHas : write.prior ++ [write.entry] <+: (before.nodes append.recipient).entries) :
    write.prior ++ [write.entry] <+: ((before.handleAppend append).nodes append.recipient).entries :=
  reached.with_storage.same_term_append_keeps_proposal queued write member sameTerm localHas

end QuorumKit.ClusterHistory
