import QuorumKit.ClusterHistory.Model.VoteFreshness
import QuorumKit.ClusterHistory.Log.Provenance

/-!
# Which prefix a vote forces the candidate to have

Raft's leader completeness argument picks the first later leader that
could be missing a committed entry. A voter that still has that entry
cannot grant a vote to such a candidate. The candidate needs a tip from
an intervening term or a tip at least as long in the entry's term. In
both cases the tip traces back to a leader that already had the prefix.
See §5.4.3 of the Raft paper.
-/

namespace QuorumKit.ClusterHistory

/-- Given the matching entry at a voter, its vote forces the candidate to
have the prefix. The premise about intervening writes is the induction
hypothesis for a proof in increasing election term order. -/
theorem StorageComparedGrant.candidate_has_prefix {voters grant started voted cluster}
    (compared : StorageComparedGrant voters grant started voted) (later : StorageContinues voters voted cluster)
    (write : Proposal) (member : write ∈ cluster.proposals)
    (matched : (voted.nodes grant.voter).entries[write.prior.length]? = some write.entry)
    (intervening : ∀ other ∈ cluster.proposals, write.entry.term < other.entry.term → other.entry.term < grant.term →
      write.prior ++ [write.entry] <+: other.prior) :
    write.prior ++ [write.entry] <+: (started.nodes grant.candidate).entries := by
  let candidate := started.nodes grant.candidate
  have disk := compared.candidateReached.disk_tip grant.candidate
  have eligible := compared.log_floor matched
  have nonempty : candidate.entries ≠ [] := by
    intro empty
    have zero : candidate.hard.lastLogTerm = 0 := by
      simpa [candidate, empty] using disk.term
    rcases eligible with newer | ⟨_, longEnough⟩
    · exact UInt64.not_lt.mpr (zero.symm ▸ UInt64.zero_le) newer
    · change write.prior.length < candidate.entries.length at longEnough
      simp [empty] at longEnough

  -- The candidate's last entry and everything before it came from one
  -- proposal. Its term and index identify which of the two cases applies.
  let tip := candidate.entries.getLast nonempty
  have tipTerm : tip.term = candidate.hard.lastLogTerm := by
    rw [disk.term]
    change tip.term = (candidate.entries.map Entry.term).getLastD 0
    simp [tip, List.getLast?_eq_some_getLast nonempty]
  have atTip : candidate.entries[candidate.entries.length - 1]? = some tip := by
    rw [← List.getLast?_eq_getElem?, List.getLast?_eq_some_getLast nonempty]
  obtain ⟨other, original, index, entry, initial⟩ := compared.candidateReached.replica_prefix_was_proposed
    grant.candidate _ tip atTip
  have otherTerm : other.entry.term = candidate.hard.lastLogTerm := (congrArg Entry.term entry).trans tipTerm
  have full : other.prior ++ [other.entry] <+: candidate.entries := by
    rw [initial]
    exact List.take_prefix _ _

  -- Transport the proposal into the same history used for the term
  -- comparison. It stays there even if the candidate has lost the entry.
  have reached := later.reached (compared.sinceStart.reached compared.candidateReached)
  have recorded := (compared.sinceStart.trans later).proposal_stays_in_history original
  rcases eligible with newer | ⟨sameTerm, longEnough⟩
  · have newerWrite : write.entry.term < other.entry.term := otherTerm.symm ▸ newer
    have olderThanElection := otherTerm.symm ▸ compared.tip_before_election
    exact (intervening other recorded newerWrite olderThanElection).trans
      ((List.prefix_append _ _).trans full)
  · have ordered : write.prior.length ≤ other.prior.length := by
      rw [index]
      change write.prior.length < candidate.entries.length at longEnough
      omega
    exact (reached.proposals_same_term_prefix write other member recorded (sameTerm.trans otherTerm.symm)
      ordered).trans full

theorem ComparedGrant.candidate_has_prefix {voters grant started voted cluster}
    (compared : ComparedGrant voters grant started voted) (later : Continues voters voted cluster)
    (write : Proposal) (member : write ∈ cluster.proposals)
    (matched : (voted.nodes grant.voter).entries[write.prior.length]? = some write.entry)
    (intervening : ∀ other ∈ cluster.proposals, write.entry.term < other.entry.term → other.entry.term < grant.term →
      write.prior ++ [write.entry] <+: other.prior) :
    write.prior ++ [write.entry] <+: (started.nodes grant.candidate).entries :=
  compared.with_storage.candidate_has_prefix later.with_storage write member matched intervening

end QuorumKit.ClusterHistory
