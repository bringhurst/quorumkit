import QuorumKit.Paxos.History.Fast.Steps

/-!
# Whose name is on the invitation?

A can bring a new name to a classic round. A prepare can force A to
carry an older name instead. Trace that name to the reply that carried
it. A fast invitation can also leave the choice to the applicant.
-/

namespace QuorumKit.Paxos.History.Fast

open QuorumKit.Paxos.Fast

variable {α : Type} [DecidableEq α] {q : Quorums} {w : World α} {proposed : α → Prop}
  {b : Ballot} {m : Permission α} {replies : List (Promise α)} {fresh : Option α}

private theorem origin {value : α} (fixed : q.recover b replies = some (.only value)) :
    ∃ r ∈ replies, ∃ v, r.accepted = some v ∧ v.value = value := by
  unfold Quorums.recover at fixed
  split at fixed <;> try contradiction
  cases chosen : highest (replies.filterMap Promise.accepted) with
  | none => simp [chosen] at fixed
  | some best =>
    have inTable := (highest_spec chosen).1
    simp only [chosen, Quorums.pick] at fixed
    split at fixed
    · cases fixed
      obtain ⟨r, member, vote⟩ := List.mem_filterMap.mp inTable
      exact ⟨r, member, best, vote, rfl⟩
    · split at fixed <;> try contradiction
      split at fixed
      · rename_i v found
        cases fixed
        have source := (List.mem_filter.mp (List.mem_of_find?_eq_some found)).1
        obtain ⟨r, member, vote⟩ := List.mem_filterMap.mp source
        exact ⟨r, member, v, vote, rfl⟩
      · cases fixed

/-- Sending an invitation can only narrow the permission from prepare.
A fixed name comes from the fresh proposal or that prepare. -/
private theorem restricted (selected : q.invite (q.owner b) b replies fresh = some m) :
    ∃ rule, q.recover b replies = some rule ∧
      (∀ name, m.allows name = true → rule.allows name = true) ∧
      (m = .free → kind b = .fast) ∧
      ∀ name, m = .only name → fresh = some name ∨ rule = .only name := by
  cases selectedRule : q.recover b replies with
  | none => simp [Quorums.invite, selectedRule] at selected
  | some rule =>
    refine ⟨rule, rfl, ?_⟩
    cases rule <;> cases fresh <;> cases fast : kind b <;>
      simp [Quorums.invite, selectedRule, fast] at selected <;> subst m <;>
      simp [Permission.allows]

/-- This evidence outlives the coordinator and any reply still on the wire. -/
structure Issued (q : Quorums) (proposed : α → Prop) (w : World α) (b : Ballot)
    (m : Permission α) : Prop where
  started : ∃ image, (b, image) ∈ (w.logs (q.owner b)).promises
  certificate : ∃ replies rule, (∀ r ∈ replies, Reported w.logs 1 b r) ∧
    q.recover b replies = some rule ∧ ∀ name, m.allows name = true → rule.allows name = true
  fast : m = .free → kind b = .fast
  input : ∀ name, m = .only name → proposed name

theorem Issued.keep {next : World α} (before : Issued q proposed w b m)
    (promises : ∀ p, (w.logs p).promises ⊆ (next.logs p).promises) : Issued q proposed next b m := by
  obtain ⟨⟨image, saved⟩, ⟨rows, rule, sent, choice, allowed⟩, fast, input⟩ := before
  refine ⟨⟨image, promises _ saved⟩, ⟨rows, rule, ?_, choice, allowed⟩, fast, input⟩
  intro r present
  obtain ⟨disk, old, vote⟩ := sent r present
  exact ⟨disk, promises _ old, vote⟩

theorem issued (recorded : ∀ p, Recorded (w.logs p))
    (proposals : ∀ p v, (1, v) ∈ (w.logs p).votes → proposed v.value)
    (started : ∃ image, (b, image) ∈ (w.logs (q.owner b)).promises)
    (sent : ∀ r ∈ replies, Reported w.logs 1 b r)
    (input : ∀ name, fresh = some name → proposed name)
    (selected : q.invite (q.owner b) b replies fresh = some m) : Issued q proposed w b m := by
  obtain ⟨rule, recover, narrow, fast, source⟩ := restricted selected
  refine ⟨started, ⟨replies, rule, sent, recover, narrow⟩, fast, ?_⟩
  intro name fixed
  rcases source name fixed with fresh | earlier
  · exact input name fresh
  subst rule

  obtain ⟨r, present, v, chosen, rfl⟩ := origin recover
  obtain ⟨disk, saved, vote⟩ := sent r present
  exact proposals r.peer v (((recorded r.peer).report saved).origin 1 v (vote.trans chosen)).1

end QuorumKit.Paxos.History.Fast
