import QuorumKit.Raft.History.Commit.Quorum
import QuorumKit.Raft.History.Election.VoterPrefix

/-!
# The voter shared by a commit and a later election

The two majorities intersect on the fixed voter list. The shared voter
wrote the committed prefix and also granted a vote to the later leader.
Trace those two facts to the disk write and the log comparison.
-/

namespace QuorumKit.Raft.History

/-- The last entry of a commit identifies an original proposal for the
whole committed prefix. The entry is from the committing leader's term. -/
theorem QuorumCommitFrom.original_proposal {history voters before record} (cert : QuorumCommitFrom history voters before record)
    (reached : StorageReached voters before) :
    ∃ write ∈ before.proposals, write.entry.term = record.term ∧ write.prior ++ [write.entry] = record.entries := by
  obtain ⟨entry, present, term⟩ := cert.currentEntry
  obtain ⟨write, member, _, original, covers⟩ := reached.replica_prefix_was_proposed record.leader _ entry present
  have index : record.index - 1 + 1 = record.index := by have := cert.positive; omega
  exact ⟨write, member, (congrArg Entry.term original).trans term, covers.trans (index ▸ cert.chosen.symm)⟩

theorem QuorumCommit.original_proposal {voters before record} (cert : QuorumCommit voters before record)
    (reached : Reached voters before) :
    ∃ write ∈ before.proposals, write.entry.term = record.term ∧ write.prior ++ [write.entry] = record.entries :=
  QuorumCommitFrom.original_proposal cert reached.with_storage

/-- Follow a voter that both wrote the prefix and voted in a later
campaign. Finding this voter does not belong to the log proof. The
intervening send premise is the induction hypothesis by term. -/
theorem StorageMatch.shared_vote {voters before last leader voter index}
    (matched : StorageMatch voters before leader voter index)
    (reached : StorageReached voters before) (path : StorageContinues voters before last)
    (campaign : Campaign) (won : campaign ∈ last.winners) (counted : voter ∈ campaign.votes)
    (write : Proposal) (member : write ∈ before.proposals) (term : write.entry.term = (before.nodes leader).hard.term)
    (laterTerm : write.entry.term < campaign.term)
    (chosen : write.prior ++ [write.entry] = (before.nodes leader).entries.take index)
    (earlierSends : EarlierSendsKeep voters last write campaign.term) :
    ∃ started beforeVote voted, PrefixVote voters last campaign voter write started beforeVote voted := by
  obtain ⟨disk, ⟨atDisk, sinceWrite⟩, diskTerm, copied⟩ := matched.written
  have prefixOnDisk := chosen ▸ copied

  -- The matching entry on this voter's disk traces to the very proposal
  -- that made the committed prefix. It was already written at this step.
  have writtenEntry : (write.prior ++ [write.entry])[write.prior.length]? = some write.entry := by simp
  have atEntry : (disk.nodes voter).entries[write.prior.length]? = some write.entry := by
    obtain ⟨suffix, log⟩ := prefixOnDisk
    rw [← log, List.getElem?_append_left (by simp), writtenEntry]
  obtain ⟨original, recorded, index, command, _⟩ := atDisk.replica_prefix_was_proposed voter _ write.entry atEntry
  have identical := reached.proposals_same_term_index original write (sinceWrite.proposal_stays_in_history recorded)
    member (congrArg Entry.term command) index
  subst original

  exact shared_voter_keeps_prefix atDisk (sinceWrite.trans path) write recorded voter campaign won counted
    prefixOnDisk (diskTerm.trans term.symm) laterTerm earlierSends

/-- Find the shared voter on the fixed voter list and follow its write
through the later vote. -/
theorem StorageQuorumCommit.shared_vote {voters before last record} (cert : StorageQuorumCommit voters before record)
    (reached : StorageReached voters before) (path : StorageContinues voters before last)
    (campaign : Campaign) (won : campaign ∈ last.winners) (laterTerm : record.term < campaign.term)
    (write : Proposal) (member : write ∈ before.proposals) (term : write.entry.term = record.term)
    (chosen : write.prior ++ [write.entry] = record.entries)
    (earlierSends : EarlierSendsKeep voters last write campaign.term) :
    ∃ voter started beforeVote voted, PrefixVote voters last campaign voter write started beforeVote voted := by
  have election := ((path.reached reached).winning_campaign_has_grants campaign won).1
  obtain ⟨voter, _, matched, counted⟩ := Foundation.majorities_intersect voters _ _ cert.quorum election
  have disk : StorageMatch voters before record.leader voter record.index := cert.writes voter (of_decide_eq_true matched)
  obtain ⟨started, beforeVote, voted, qualified⟩ := disk.shared_vote reached path campaign won
    (List.contains_iff_mem.mp counted) write member (term.trans cert.term.symm) (term ▸ laterTerm)
    (chosen.trans cert.chosen) earlierSends
  exact ⟨voter, started, beforeVote, voted, qualified⟩

end QuorumKit.Raft.History
