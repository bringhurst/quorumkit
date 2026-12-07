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

/-- A request from the term of an original write preserves its prefix
at a receiver that already has it. Election safety identifies the sender
with the writer. The same campaign can only grow its log. -/
theorem same_term_append_keeps_proposal {voters before append} (reached : Reached voters before)
    (queued : Message.append append ∈ before.network) (write : Proposal) (member : write ∈ before.proposals)
    (sameTerm : append.term = write.entry.term)
    (localHas : write.prior ++ [write.entry] <+: (before.nodes append.recipient).entries) :
    write.prior ++ [write.entry] <+: ((before.handleAppend append).nodes append.recipient).entries := by
  obtain ⟨sent, earlier, later, source⟩ := append_follows_leader_send reached append queued
  obtain ⟨campaign, active, won⟩ := source.electedSender
  obtain ⟨prev, count, made⟩ := source.made
  obtain ⟨_, _, sentTerm, _, _⟩ := Node.makeAppend_source made
  obtain ⟨sender, campaignTerm, electedAtSend⟩ := active_campaign_identity earlier append.sender campaign active
  obtain ⟨writer, electedAtWrite, writeTerm, author⟩ := proposal_has_elected_writer reached write member
  have term := sentTerm.symm.trans sameTerm
  have sameWriter := election_safety reached campaign writer (winner_stays_in_history later (electedAtSend won))
    electedAtWrite (campaignTerm.trans (term.trans writeTerm.symm))
  have owner := sender.symm.trans (sameWriter.trans author)

  apply append_keeps_comparable_prefix earlier later made localHas
  by_cases present : write ∈ sent.proposals
  · -- The sender had already written the entry when it queued the batch.
    left
    rw [owner]
    apply proposal_prefix_at_live_campaign earlier write present
    · simpa only [← owner] using term.symm
    · simp [← owner, active]
  · -- The write happened later. The log at send time was already a
    -- prefix of the log that the writer extended with the new command.
    right
    obtain ⟨_, path, _, atTerm, ⟨_, live, _⟩, base⟩ := proposal_follows_write later present member
    rw [owner] at term ⊢
    have grows := (campaign_grows_prefix path write.leader (atTerm.trans term.symm) (by simp [live])).2
    rw [base] at grows
    exact grows.trans (List.prefix_append _ _)

end QuorumKit.ClusterHistory
