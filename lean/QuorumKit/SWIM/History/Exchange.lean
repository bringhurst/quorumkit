import QuorumKit.SWIM.Exchange
import QuorumKit.SWIM.History.Gossip

/-!
# Can a delayed packet undo a full exchange?

A sees a suspicion at 7, B sees a leave at 7, C still has the arrival
at 6. For this subject the report with the greatest incarnation and
then the highest rank wins in every delivery order. Arrival times and
send counts can differ.
-/

namespace QuorumKit.SWIM.History

variable {first second third : Report}

private theorem tied (subject : first.subject = second.subject) (incarnation : first.incarnation = second.incarnation)
    (rank : first.state.rank = second.state.rank) : first = second := by
  have state : first.state = second.state := by
    revert rank
    cases first.state <;> cases second.state <;> decide
  cases first
  cases second
  simp_all

theorem merge_self (report : Report) : report.merge report = report := by simp [Report.merge]

theorem merge_comm (same : first.subject = second.subject) : first.merge second = second.merge first := by
  simp only [Report.merge, Report.supersedes, decide_eq_true_eq, same, true_and]
  split <;> split
  all_goals first | rfl | omega | exact tied same (by omega) (by omega)

theorem merge_assoc (sameFirst : first.subject = second.subject) (sameSecond : second.subject = third.subject) :
    (first.merge second).merge third = first.merge (second.merge third) := by
  simp only [Report.merge, Report.supersedes, decide_eq_true_eq]
  repeat' split
  all_goals simp only [sameFirst, sameSecond, true_and] at *
  all_goals first | rfl | omega

/-- A present row either wins the comparison or is replaced. Each
subject occurs once in the table built by `Spread`. -/
theorem record_merge {gossip : Gossip} {sent : List Report} {copies : Nat}
    (run : Spread copies gossip sent) (present : current ∈ gossip.snapshot) (same : current.subject = news.subject) :
    current.merge news ∈ (gossip.record news).snapshot := by
  obtain ⟨entry, member, rfl⟩ := List.mem_map.mp present
  unfold Gossip.record
  split
  · rename_i skipped
    obtain ⟨other, was, matchId, older⟩ := skipped
    have eq : entry = other := by
      have eq := same.trans matchId.symm
      obtain ⟨entryIndex, hi, rfl⟩ := List.mem_iff_getElem.mp member
      obtain ⟨otherIndex, hj, rfl⟩ := List.mem_iff_getElem.mp was
      have index : entryIndex = otherIndex := by
        apply run.unique.getElem_inj (hi := by simpa) (hj := by simpa) |>.mp
        simpa using eq
      subst otherIndex
      rfl
    subst other
    simp only [Report.merge, older]
    exact List.mem_map_of_mem member
  · rename_i fresh
    have wins : news.supersedes entry.report :=
      Decidable.byContradiction fun older => fresh ⟨entry, member, same, older⟩
    simp [Report.merge, wins, Gossip.snapshot]

/-- Receiving a table adds no sends. Each row passes through the
ordinary gossip check, including rows learned from a returning peer. -/
theorem Spread.receive {gossip : Gossip} {sent : List Report} {copies : Nat}
    (run : Spread copies gossip sent) (batch : List Report) : Spread copies (gossip.receive batch) sent := by
  induction batch generalizing gossip with
  | nil => exact run
  | cons row _ receiveRest => exact receiveRest (run.record row)

/-- A delayed arrival from a departing identity cannot undo its leave. -/
theorem leave_wins (disk : Owner) (old : Report) (same : old.subject = disk.node)
    (prior : old.incarnation ≤ disk.incarnation) : disk.leave.report.merge old = disk.leave.report := by
  have rank : old.state.rank ≤ 3 := by cases old.state <;> decide
  simp [Report.merge, Report.supersedes, Owner.report, Owner.leave, Health.rank, same]
  split <;> first | rfl | omega

theorem restart_newer {disk fresh : Owner} (restarted : disk.restart = some fresh) :
    fresh.report.supersedes disk.report := by
  unfold Owner.restart at restarted
  split at restarted <;> simp at restarted
  subst fresh
  simp [Report.supersedes, Owner.report]

end QuorumKit.SWIM.History
