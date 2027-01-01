import QuorumKit.AtomicCommit.Checkpoint
import QuorumKit.AtomicCommit.History.TwoPhase

/-!
# Which evidence survives a participant checkpoint?

The participant recovers its own vote and result together. In two-phase
commit the coordinator's saved decision justifies each local commit.
A replicated coordinator or Paxos Commit uses its own agreement proof
for the same preparation condition.
-/

namespace QuorumKit.AtomicCommit.History

variable {transaction : Transaction} {group : Nat} {disk : Participant}

/-- Recovering the entire participant also recovers the reservation and
any result the participant can return on retry. -/
theorem reopen (valid : transaction.valid) (member : group ∈ transaction.groups)
    (prepared : disk.learned = some .commit → disk.vote = some .prepared) :
    (disk.checkpoint transaction group).reopen transaction group = some disk := by
  by_cases committed : disk.learned = some .commit
  · simp [Participant.checkpoint, Checkpoint.reopen, guard, valid, member, committed, prepared committed]
    rw [← committed, ← prepared committed]
  · simp [Participant.checkpoint, Checkpoint.reopen, guard, valid, member, committed]

theorem scope {image : Checkpoint} (opened : image.reopen transaction group = some disk) :
    image = disk.checkpoint transaction group ∧ group ∈ transaction.groups ∧ transaction.valid := by
  simp [Checkpoint.reopen, guard, Option.bind_eq_some_iff] at opened
  obtain ⟨⟨valid, member⟩, ⟨owner, id⟩, _, rfl⟩ := opened
  exact ⟨by simp [Participant.checkpoint, ← owner, ← id], member, valid⟩

/-- Both `Safe.contract` and `Evidence.contract` require every group's
prepare before any group learns commit. Use the local instance here. -/
theorem reopen_part {parts : Nat → Participant}
    (safe : Specification.AtomicCommit .commit transaction.groups
      (fun g => (parts g).vote = some .prepared) (fun g => (parts g).learned))
    (valid : transaction.valid) (member : group ∈ transaction.groups) :
    ((parts group).checkpoint transaction group).reopen transaction group = some (parts group) := by
  apply reopen valid member
  intro learned
  exact safe.ready group learned group member

/-- On restart the coordinator reads the saved decision before trying
any delayed votes. Even a different inbox cannot replace the result. -/
theorem reopen_decision (valid : transaction.valid) (result : Outcome) (replies : List Reply) :
    transaction.decide ((Proposal.mk transaction result).reopenDecision transaction) replies = some result := by
  simp [Proposal.reopenDecision, Transaction.decide, guard, valid]

end QuorumKit.AtomicCommit.History
