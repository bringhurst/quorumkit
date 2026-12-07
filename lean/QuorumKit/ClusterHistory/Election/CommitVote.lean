import QuorumKit.ClusterHistory.Commit
import QuorumKit.ClusterHistory.Election.VoterPrefix

/-!
# The voter shared by a commit and a later election

The two majorities intersect on the fixed voter list. The shared voter
wrote the committed prefix and also granted a vote to the later leader.
Trace those two facts to the disk write and the log comparison.
-/

namespace QuorumKit.ClusterHistory

/-- The last entry of a commit identifies an original proposal for the
whole committed prefix. The entry is from the committing leader's term. -/
theorem QuorumCommit.original_proposal {voters before record} (cert : QuorumCommit voters before record)
    (reached : Reached voters before) :
    ∃ write ∈ before.proposals, write.entry.term = record.term ∧ write.prior ++ [write.entry] = record.entries := by
  obtain ⟨entry, present, term⟩ := cert.currentEntry
  obtain ⟨write, member, _, original, covers⟩ := replica_prefix_was_proposed reached record.leader _ entry present
  have index : record.index - 1 + 1 = record.index := by have := cert.positive; omega
  exact ⟨write, member, (congrArg Entry.term original).trans term, covers.trans (index ▸ cert.chosen.symm)⟩

/-- A shared voter has the committed prefix when it grants the vote.
The intervening send premise is the induction hypothesis by term. -/
theorem QuorumCommit.shared_vote {voters before last record} (cert : QuorumCommit voters before record)
    (reached : Reached voters before) (path : Continues voters before last)
    (campaign : Campaign) (won : campaign ∈ last.winners) (laterTerm : record.term < campaign.term)
    (write : Proposal) (member : write ∈ before.proposals) (term : write.entry.term = record.term)
    (chosen : write.prior ++ [write.entry] = record.entries)
    (earlierSends : EarlierSendsKeep voters last write campaign.term) :
    ∃ voter started voted, let grant : Grant := ⟨voter, campaign.term, campaign.candidate⟩
      voter ∈ campaign.votes ∧ ComparedGrant voters grant started voted ∧ Continues voters voted last ∧
        write.prior ++ [write.entry] <+: (voted.nodes voter).entries := by
  have final := path.reached reached
  have elected := (winning_campaign_has_grants final campaign won).1
  obtain ⟨voter, _, matched, counted⟩ := majorities_intersect voters _ _ cert.quorum elected
  have vote := List.contains_iff_mem.mp counted
  obtain ⟨disk, atDisk, sinceWrite, diskTerm, copied⟩ := (cert.writes voter (of_decide_eq_true matched)).written
  have prefixOnDisk := (chosen.trans cert.chosen) ▸ copied

  -- The matching entry on this voter's disk traces to the very proposal
  -- that made the committed prefix. It was already written at this step.
  have writtenEntry : (write.prior ++ [write.entry])[write.prior.length]? = some write.entry := by simp
  have atEntry : (disk.nodes voter).entries[write.prior.length]? = some write.entry := by
    obtain ⟨suffix, log⟩ := prefixOnDisk
    rw [← log, List.getElem?_append_left (by simp), writtenEntry]
  obtain ⟨original, recorded, index, command, _⟩ := replica_prefix_was_proposed atDisk voter _ write.entry atEntry
  have identical := proposals_same_term_index reached original write (proposal_stays_in_history sinceWrite recorded)
    member (congrArg Entry.term command) index
  subst original

  obtain ⟨started, voted, compared, later, kept⟩ := shared_voter_keeps_prefix atDisk (sinceWrite.trans path) write
    recorded voter campaign won vote prefixOnDisk (diskTerm.trans (cert.term.trans term.symm))
    (term ▸ laterTerm) earlierSends
  exact ⟨voter, started, voted, vote, compared, later, kept⟩

end QuorumKit.ClusterHistory
