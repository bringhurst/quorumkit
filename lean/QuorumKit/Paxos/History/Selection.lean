import QuorumKit.Paxos.Proposer

/-!
# Which reply carries the next proposal?

B reports Steve at 3. C reports Shirley at 5. The prepare quorum found
B, and the proposer chose C's value. To reason about that choice we need
two facts: the selected vote came from a reply, and it is at least as
recent as B's vote.
-/

namespace QuorumKit.Paxos.History

variable {α : Type}

/-- The host authenticates the senders. The proposer checks that each
member appears at most once and reports only earlier votes. -/
theorem valid_batch_iff {members : List Peer} {b : Ballot} {rows : List (Promise α)} :
    Promise.validBatch members b rows = true ↔
      b ≠ 0 ∧ (rows.map Promise.peer).Nodup ∧ ∀ r ∈ rows, r.ballot = b ∧ r.peer ∈ members ∧
        ∀ v, r.accepted = some v → v.ballot ≠ 0 ∧ v.ballot < b := by
  simp [Promise.validBatch, Option.all_eq_true, and_assoc]

theorem highest_empty {votes : List (Vote α)} (empty : highest votes = none) : votes = [] := by
  cases votes with
  | nil => rfl
  | cons head tail =>
    unfold highest at empty
    split at empty
    · contradiction
    · split at empty <;> contradiction

theorem highest_spec {votes : List (Vote α)} {best : Vote α}
    (selected : highest votes = some best) :
    best ∈ votes ∧ ∀ v ∈ votes, v.ballot ≤ best.ballot := by
  induction votes generalizing best with
  | nil => simp [highest] at selected
  | cons head tail ih =>
    cases rest : highest tail with
    | none =>
      have empty := highest_empty rest
      simp [empty, highest] at selected
      simp [empty, selected]
    | some winner =>
      obtain ⟨member, bounds⟩ := ih rest
      by_cases higher : winner.ballot < head.ballot
      · simp [highest, rest, higher] at selected
        subst best
        exact ⟨List.mem_cons_self, fun v h => (List.mem_cons.mp h).elim
          (fun same => same ▸ UInt64.le_refl _) (fun old => UInt64.le_trans (bounds v old) (UInt64.le_of_lt higher))⟩
      · simp [highest, rest, higher] at selected
        subst best
        exact ⟨List.mem_cons_of_mem _ member, fun v h => (List.mem_cons.mp h).elim
          (fun same => same ▸ UInt64.not_lt.mp higher) (bounds v)⟩

/-- A marker in a proposal came from the new request or a reported vote. -/
theorem proposal_value {c : Configuration} {replies : List (Promise α)} {fresh : α} {p : Vote α}
    (issued : propose c p.ballot replies fresh = some p) :
    p.value = fresh ∨ ∃ r ∈ replies, ∃ v, r.accepted = some v ∧ p.value = v.value := by
  have source := (proposal_source issued).2
  cases chosen : highest (replies.filterMap Promise.accepted) with
  | none => exact Or.inl (by simpa [chosen] using source)
  | some best =>
    obtain ⟨r, present, vote⟩ := List.mem_filterMap.mp (highest_spec chosen).1
    exact Or.inr ⟨r, present, best, vote, by simpa [chosen] using source⟩

/-- A single occupied reply rules out the proposer's fresh value as a
fallback. The selected vote can come from another peer. -/
theorem highest_value {replies : List (Promise α)} {fresh value : α}
    (selected : value = ((highest (replies.filterMap Promise.accepted)).map Vote.value).getD fresh)
    {reply : Promise α} (fromPeer : reply ∈ replies)
    {prior : Vote α} (occupied : reply.accepted = some prior) :
    ∃ r ∈ replies, ∃ v, r.accepted = some v ∧ prior.ballot ≤ v.ballot ∧ value = v.value := by
  have member : prior ∈ replies.filterMap Promise.accepted :=
    List.mem_filterMap.mpr ⟨reply, fromPeer, occupied⟩
  cases chosen : highest (replies.filterMap Promise.accepted) with
  | none =>
    rw [highest_empty chosen] at member
    contradiction
  | some best =>
    obtain ⟨actual, bounds⟩ := highest_spec chosen
    obtain ⟨r, present, vote⟩ := List.mem_filterMap.mp actual
    refine ⟨r, present, best, vote, bounds prior member, ?_⟩
    simpa [chosen] using selected

theorem selection {c : Configuration} {replies : List (Promise α)} {fresh : α} {p : Vote α}
    (issued : propose c p.ballot replies fresh = some p) {reply : Promise α} (fromPeer : reply ∈ replies)
    {prior : Vote α} (occupied : reply.accepted = some prior) :
    ∃ r ∈ replies, ∃ v, r.accepted = some v ∧ prior.ballot ≤ v.ballot ∧ p.value = v.value :=
  highest_value (proposal_source issued).2 fromPeer occupied

end QuorumKit.Paxos.History
