import QuorumKit.BPCon.History.Quorum
import QuorumKit.BPCon.Justification

/-!
# Why can a later approval stand in for an earlier one?

A coordinator cites ballot two. C last approved Steve in ballot four.
If C tells the truth, cite four in PCon. Every vote at or below two
is also below four. See condition (b′) in *Byzantizing Paxos by
Refinement*, §5, pp. 9–10.
-/

namespace QuorumKit.BPCon.History

variable {α : Type} {group : Roster} {sent : PCon.Sends α} {b c : Ballot} {name : α}

/-- The link between one honest 1b and the abstract sends. Its last vote
covers all lower ballots. Each approval came from a legal permission.
A faulty sender owes us none of these facts. -/
structure Genuine (sent : PCon.Sends α) (b : Ballot) (row : Report α) : Prop where
  promise : PCon.Message.promise row.peer b ∈ sent
  covers : ∀ d < b, ∀ x, PCon.Message.vote row.peer d x ∈ sent →
    ∃ v, row.vote = some v ∧ (d < v.ballot ∨ (d = v.ballot ∧ x = v.name))
  cleared : ∀ v ∈ row.approvals, PCon.Message.permit v.ballot v.name ∈ sent

namespace View

variable (view : View group) {rows : List (Report α)}

/-- Take just the honest part of a set of 1b replies. Each voter there
has made the promise and passes the test that selected this set. -/
private theorem answers (test : Report α → Bool)
    (genuine : ∀ row ∈ rows, view.faulty row.peer = false → Genuine sent b row)
    (enough : group.quorum ((rows.filter test).map Report.peer) = true) :
    ∃ peers, view.abstractGroup.quorum peers ∧
      (∀ p ∈ peers, PCon.Message.promise p b ∈ sent) ∧
      ∀ p ∈ peers, ∃ row, row.peer = p ∧ Genuine sent b row ∧ test row = true := by
  have found : ∀ p ∈ view.real ((rows.filter test).map Report.peer),
      ∃ row, row.peer = p ∧ Genuine sent b row ∧ test row = true := by
    intro p member
    obtain ⟨listed, honest⟩ := List.mem_filter.mp member
    obtain ⟨row, present, rfl⟩ := List.mem_map.mp listed
    obtain ⟨original, passed⟩ := List.mem_filter.mp present
    exact ⟨row, rfl, genuine _ original (by simpa using honest), passed⟩

  refine ⟨_, view.project enough, ?_, found⟩
  intro p member
  obtain ⟨row, rfl, saved, _⟩ := found p member
  exact saved.promise

variable [DecidableEq α]

private theorem earlier
    (genuine : ∀ row ∈ rows, view.faulty row.peer = false → Genuine sent b row)
    (valid : rows.all (·.valid b) = true)
    (enough : group.witnesses ((rows.filter (·.backs c name)).map Report.peer) = true) :
    ∃ k, c ≤ k ∧ k < b ∧ PCon.Message.permit k name ∈ sent := by
  obtain ⟨peer, present, honest⟩ := view.witness enough
  obtain ⟨row, member, rfl⟩ := List.mem_map.mp present
  obtain ⟨listed, backs⟩ := List.mem_filter.mp member
  obtain ⟨v, old, check⟩ := List.any_eq_true.mp backs
  obtain ⟨lower, rfl⟩ := of_decide_eq_true check
  have fields := List.all_eq_true.mp valid row listed
  have prior := (Bool.and_eq_true_iff.mp (Bool.and_eq_true_iff.mp fields).1).2
  exact ⟨v.ballot, lower, of_decide_eq_true (List.all_eq_true.mp prior v old),
    (genuine row listed honest).cleared v old⟩

/-- A checked BPCon justification allows the corresponding PCon 1c.
Check the proposal separately from the reports for earlier ballots. -/
theorem permits {input : α → Prop} {proof : Justification α}
    (applicant : input name)
    (genuine : ∀ row ∈ proof.reports, view.faulty row.peer = false → Genuine sent b row)
    (legal : proof.check group b name = true) :
    PCon.Enabled view.abstractGroup input sent (.permit b name) := by
  unfold Justification.check at legal
  obtain ⟨checked, reason⟩ := Bool.and_eq_true_iff.mp legal
  cases prior : proof.prior with
  | none =>
    rw [prior] at reason
    obtain ⟨peers, quorum, promises, empty⟩ := view.answers (·.vote.isNone) genuine reason
    refine .permit _ _ applicant peers quorum promises (.empty ?_)
    intro p member d lower x vote
    obtain ⟨row, rfl, report, blank⟩ := empty p member
    obtain ⟨v, yes, _⟩ := report.covers d lower x vote
    simp [yes] at blank
  | some c =>
    rw [prior] at reason
    obtain ⟨pair, witnesses⟩ := Bool.and_eq_true_iff.mp reason
    obtain ⟨peers, quorum, promises, fits⟩ := view.answers (·.fits c name) genuine
      (Bool.and_eq_true_iff.mp pair).2
    obtain ⟨k, lower, upper, permission⟩ := view.earlier genuine (Bool.and_eq_true_iff.mp checked).2 witnesses

    refine .permit _ _ applicant peers quorum promises (.earlier k upper permission ?_)
    intro p member d lt x vote
    obtain ⟨row, rfl, report, bound⟩ := fits p member
    obtain ⟨v, last, old⟩ := report.covers d lt x vote
    simp [Report.fits, last] at bound
    rcases old with earlier | ⟨rfl, rfl⟩
    · have before : v.ballot ≤ c := bound.elim Nat.le_of_lt (fun eq => Nat.le_of_eq eq.1)
      exact .inl (Nat.lt_of_lt_of_le earlier (Nat.le_trans before lower))
    · rcases bound with below | ⟨same, equal⟩
      · exact .inl (Nat.lt_of_lt_of_le below lower)
      · rcases Nat.eq_or_lt_of_le lower with rfl | after
        · exact .inr ⟨same, equal⟩
        · exact .inl (same ▸ after)

end View
end QuorumKit.BPCon.History
