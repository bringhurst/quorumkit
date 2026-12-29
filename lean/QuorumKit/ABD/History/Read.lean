import QuorumKit.ABD.Client

/-!
# Where did Bob's answer come from?

A and B answer Bob's query. The result must be one of their replies
and at least as new as both of them. The first fact traces the name
back to a writer. The second lets us compare successive reads.
-/

namespace QuorumKit.ABD.History

variable {α : Type} {answers : List (Report α)} {best : Report α}

private theorem no_report (empty : highest answers = none) : answers = [] := by
  cases answers with
  | nil => rfl
  | cons first rest =>
    simp only [highest] at empty
    split at empty
    · contradiction
    split at empty <;> contradiction

theorem maximum (found : highest answers = some best) :
    best ∈ answers ∧ ∀ r ∈ answers, r.cell.tag ≤ best.cell.tag := by
  induction answers generalizing best with
  | nil => contradiction
  | cons first rest ih =>
    simp only [highest] at found
    cases tail : highest rest with
    | none =>
      simp only [tail, Option.some.injEq] at found
      subst best
      simp [no_report tail, Tag.le_refl]
    | some next =>
      obtain ⟨member, greatest⟩ := ih tail
      simp only [tail] at found
      split at found
      · next newer =>
          cases found
          refine ⟨List.mem_cons_of_mem _ member, ?_⟩
          intro r h
          rcases List.mem_cons.mp h with rfl | later
          · exact Tag.le_of_lt newer
          · exact greatest _ later
      · next older =>
          cases found
          refine ⟨List.mem_cons_self, ?_⟩
          intro r h
          rcases List.mem_cons.mp h with rfl | later
          · exact Tag.le_refl _
          · exact Tag.trans (greatest _ later) (Tag.le_of_not_lt older)

theorem selected {group : Group} {id : Request} (chosen : select group id answers = some best) :
    group.enough group.queries (answers.map (·.peer)) = true ∧ best ∈ answers ∧
    ∀ r ∈ answers, r.request = id ∧ r.cell.tag ≤ best.cell.tag := by
  unfold select at chosen
  split at chosen
  · next valid =>
      obtain ⟨current, quorum⟩ := Bool.and_eq_true_iff.mp valid
      obtain ⟨member, greatest⟩ := maximum chosen
      exact ⟨quorum, member, fun r h =>
        ⟨eq_of_beq (List.all_eq_true.mp current r h), greatest r h⟩⟩
  · contradiction

/-- Trace a read through a server that acknowledged the earlier operation.
The server may have installed a newer pair before answering this query. -/
theorem read_after {group : Group} {id previous : Request} {acks : List Ack} {tag : Tag}
    (written : acknowledged group previous tag acks = true)
    (chosen : select group id answers = some best)
    (durable : ∀ a ∈ acks, ∀ r ∈ answers, a.peer = r.peer → a.saved ≤ r.cell.tag) :
    tag ≤ best.cell.tag := by
  obtain ⟨saved, current⟩ := Bool.and_eq_true_iff.mp written
  obtain ⟨seen, _, greatest⟩ := selected chosen
  obtain ⟨peer, inAcks, inAnswers⟩ := Group.intersect saved seen
  obtain ⟨a, ha, aPeer⟩ := List.mem_map.mp inAcks
  obtain ⟨r, hr, rPeer⟩ := List.mem_map.mp inAnswers

  have lower := (of_decide_eq_true (List.all_eq_true.mp current a ha)).2.2
  have later := durable a ha r hr (aPeer.trans rPeer.symm)
  exact Tag.trans lower (Tag.trans later (greatest r hr).2)

end QuorumKit.ABD.History
