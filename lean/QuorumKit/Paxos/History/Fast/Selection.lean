import QuorumKit.Paxos.History.Agreement
import QuorumKit.Paxos.History.Fast.Quorum

/-!
# When can the new coordinator pick a fresh name?

Suppose ACDE chose Steve. Ask ABC. B reports Shirley and the others
report Steve. We must find Steve even if B's answer came first. What
if one reply shows a higher round? Follow the votes back one round at
a time. See Lamport, *Fast Paxos*, §3.1 and Figure 2.
-/

namespace QuorumKit.Paxos.History.Fast

open QuorumKit.Paxos.Fast

variable {α : Type} {rules : Quorums} {replies : List (Promise α)} {best win : Vote α}

/-- The vote lookup uses the same promise that put this voter in the
prepare quorum. A promise can also report an empty slot. -/
theorem lookup {peer : Peer} (heard : peer ∈ replies.map Promise.peer) :
    ∃ r ∈ replies, r.peer = peer ∧ report replies peer = r.accepted := by
  unfold report
  cases found : replies.find? (·.peer == peer) with
  | none =>
    obtain ⟨r, member, source⟩ := List.mem_map.mp heard
    exact False.elim (List.find?_eq_none.mp found r member (beq_iff_eq.mpr source))
  | some r =>
    have same := List.find?_some found
    exact ⟨r, List.mem_of_find?_eq_some found, beq_iff_eq.mp same, rfl⟩

variable [DecidableEq α]

/-- Recover the only possible name even if the first high vote we
looked at carried another one. -/
theorem pick_possible (valid : rules.valid = true)
    (prepared : rules.classic.prepareCount ≤ rules.classic.count (replies.map Promise.peer))
    (fast : kind best.ballot = .fast) (same : win.ballot = best.ballot)
    (possible : rules.possible (replies.map Promise.peer) (report replies) win = true) :
    rules.pick replies best = some (.only win.value) := by
  obtain ⟨peer, heard, supports, _⟩ := witness valid prepared possible possible
  obtain ⟨r, member, _, found⟩ := lookup heard
  have present : win ∈ (replies.filterMap Promise.accepted).filter (·.ballot == best.ballot) :=
    List.mem_filter.mpr ⟨List.mem_filterMap.mpr ⟨r, member, found.symm.trans supports⟩,
      beq_iff_eq.mpr same⟩

  simp only [Quorums.pick, fast, reduceCtorEq, ↓reduceIte]
  split
  · rename_i unanimous
    have equal : win = best := beq_iff_eq.mp (List.all_eq_true.mp unanimous win present)
    rw [equal]
  · split
    · rename_i v choice
      have passed := List.find?_some choice
      rw [unique valid prepared passed possible]
    · rename_i missing
      exact False.elim (List.find?_eq_none.mp missing win present possible)

/-- When all highest reports agree, the coordinator has to use that
name even if too few votes remain for a fast quorum. -/
theorem pick_unanimous (rules : Quorums)
    (same : ∀ v ∈ replies.filterMap Promise.accepted, v.ballot = best.ballot → v = best) :
    rules.pick replies best = some (.only best.value) := by
  unfold Quorums.pick
  apply ite_eq_left
  apply List.all_eq_true.mpr
  intro v present
  obtain ⟨found, top⟩ := List.mem_filter.mp present
  exact beq_iff_eq.mpr (same v found (beq_iff_eq.mp top))

end QuorumKit.Paxos.History.Fast
