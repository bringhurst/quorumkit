import QuorumKit.Paxos.History.Reachable

/-!
# How long must the printer wait?

Slot two has enough votes for Steve. Slot one is still empty. Try to
apply Steve now. The next slot is one, so the printer has to wait.
When the leader fills that hole, a no-op takes its place in the log.
See Lamport, Paxos Made Simple, §3.
-/

namespace QuorumKit.Paxos.History

variable {α : Type} [DecidableEq α] {group : Configuration} {state next : State α}

/-- A learner can hear decisions in any order. For an announcement,
trace the matching acknowledgments at the leader that sent it. A restart
starts a new observation from the empty prefix. -/
inductive Delivery (group : Configuration) (state : State α) : List (Slot × Vote α) → List α → Prop where
  | empty : Delivery group state [] []
  | hear {inbox applied s v} (prior : Delivery group state inbox applied)
      (answers : List (Peer × Vote α))
      (sent : ∀ r ∈ answers, (s, r.2) ∈ (state.logs r.1).votes)
      (enough : learned group v answers = true) :
      Delivery group state ((s, v) :: inbox) applied
  | print {inbox applied v} (prior : Delivery group state inbox applied)
      (ready : (applied.length + 1, v) ∈ inbox) :
      Delivery group state inbox (applied ++ [v.value])

namespace Delivery

variable {inbox : List (Slot × Vote α)} {applied : List α}

/-- Each delivery needs only the votes the learner heard. -/
theorem keep_votes (prior : Delivery group state inbox applied)
    (votes : ∀ p, (state.logs p).votes ⊆ (next.logs p).votes) : Delivery group next inbox applied := by
  induction prior with
  | empty => exact .empty
  | hear _ answers sent enough ih =>
    exact .hear ih answers (fun r member => votes _ (sent r member)) enough
  | print _ ready ih => exact .print ih ready

/-- The evidence behind a prior observation survives later disk writes. -/
theorem keep (prior : Delivery group state inbox applied) (event : Step group state next) :
    Delivery group next inbox applied := prior.keep_votes event.votes

theorem sound (delivery : Delivery group state inbox applied) (run : Reached group state) :
    (∀ s v, (s, v) ∈ inbox → run.execution.Chosen s v) ∧ run.execution.Applied applied := by
  induction delivery with
  | empty => simp [Execution.Applied]
  | hear _ answers sent enough ih =>
    refine ⟨?_, ih.2⟩
    intro s v member
    rcases List.mem_cons.mp member with same | earlier
    · obtain ⟨rfl, rfl⟩ := Prod.mk.inj same
      exact run.execution.learned_chosen (replies := answers) sent enough
    · exact ih.1 _ _ earlier
  | @print known values v _ ready ih =>
    refine ⟨ih.1, ?_⟩
    intro i value present
    by_cases old : i < values.length
    · rw [List.getElem?_append_left old] at present
      exact ih.2 i value present

    rw [List.getElem?_append_right (Nat.le_of_not_lt old), List.getElem?_singleton] at present
    split at present
    · rename_i last
      have : i = values.length := Nat.le_antisymm (Nat.le_of_sub_eq_zero last) (Nat.le_of_not_lt old)
      subst i
      cases present
      exact ⟨v.ballot, ih.1 _ _ ready⟩
    · contradiction

/-- Any collection of learner observations, including those made before
an earlier restart, fits one consecutive log. -/
theorem prefix_agreement (run : Reached group state) {observed : List (List α)}
    (heard : ∀ xs ∈ observed, ∃ known, Delivery group state known xs) :
    Specification.PrefixAgreement observed := by
  apply run.execution.prefix_agreement
  intro xs member
  obtain ⟨_, delivery⟩ := heard xs member
  exact (delivery.sound run).2

end Delivery
end QuorumKit.Paxos.History
