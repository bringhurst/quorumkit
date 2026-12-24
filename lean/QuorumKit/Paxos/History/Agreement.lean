import QuorumKit.Paxos.History.Acceptor
import QuorumKit.Paxos.History.Selection
import QuorumKit.Paxos.Learner

/-!
# Can two cashiers choose different winners?

The first cashier collected enough votes for Ada. A later cashier can
hear about a still higher vote in one of the prepare replies. Follow that
vote back to the proposal that produced it. Each step lowers the ballot,
so eventually we reach Ada. This is Lamport's P2b induction in
[Paxos Made Simple](https://lamport.azurewebsites.net/pubs/paxos-simple.pdf), §2.2.
-/

namespace QuorumKit.Paxos.History

variable {α : Type} [DecidableEq α]

/-- Project one durable prepare reply onto the requested slot. -/
def Reported (logs : Peer → Local α) (s : Slot) (b : Ballot) (reply : Promise α) : Prop :=
  ∃ image, (b, image) ∈ (logs reply.peer).promises ∧ image.accepted s = reply.accepted

/-- A fixed group of honest peers. Messages may be lost, delayed or
repeated. Each acceptor follows its own disk order. Every proposal uses
genuine replies for its ballot. A ballot owner never changes its mind
about a slot, even across a restart. No timing assumption is needed. -/
structure Execution (α : Type) [DecidableEq α] where
  config : Configuration
  valid : config.valid = true
  logs : Peer → Local α
  recorded : ∀ peer, Recorded (logs peer)
  issued : Slot → Vote α → Prop
  owner : ∀ s p q, issued s p → issued s q → p.ballot = q.ballot → p.value = q.value
  source : ∀ peer s p, (s, p) ∈ (logs peer).votes → issued s p
  prepare : ∀ s p, issued s p → ∃ replies fresh,
    (∀ r ∈ replies, Reported logs s p.ballot r) ∧ propose config p.ballot replies fresh = some p

namespace Execution

variable (run : Execution α) {s : Slot} {p q : Vote α}

/-- The quorum may have voted even if the cashier never saw its replies. -/
def Chosen (s : Slot) (p : Vote α) : Prop :=
  ∃ peers, run.config.acceptCount ≤ run.config.count peers ∧
    ∀ peer ∈ peers, (s, p) ∈ (run.logs peer).votes

theorem learned_chosen {replies : List (Peer × Vote α)}
    (authentic : ∀ r ∈ replies, (s, r.2) ∈ (run.logs r.1).votes)
    (observed : learned run.config p replies = true) : run.Chosen s p := by
  have quorum := (Bool.and_eq_true_iff.mp observed).2
  refine ⟨supporters p replies, of_decide_eq_true (Bool.and_eq_true_iff.mp quorum).2, ?_⟩
  intro peer counted
  obtain ⟨⟨id, vote⟩, delivered, equal⟩ := List.mem_filterMap.mp counted
  simp at equal
  obtain ⟨rfl, rfl⟩ := equal
  exact authentic _ delivered

private theorem chosen_issued (chosen : run.Chosen s p) : run.issued s p := by
  obtain ⟨peers, enough, votes⟩ := chosen
  cases peers with
  | nil =>
    have valid := run.valid
    simp [Configuration.valid, validCounts] at valid
    simp [Configuration.count] at enough
    omega
  | cons peer rest => exact run.source peer s p (votes _ List.mem_cons_self)

/-- The prepare quorum hits a voter for `p`. The maximum reply may come
from another peer, so its ballot can lie strictly between `p` and `q`. -/
private theorem predecessor (chosen : run.Chosen s p) (issued : run.issued s q)
    (later : p.ballot < q.ballot) :
    ∃ v, run.issued s v ∧ p.ballot ≤ v.ballot ∧ v.ballot < q.ballot ∧ q.value = v.value := by
  obtain ⟨peers, enough, voters⟩ := chosen
  obtain ⟨replies, fresh, authentic, proposed⟩ := run.prepare s q issued
  have prepared := (proposal_source proposed).1

  obtain ⟨peer, asked, voted⟩ := Configuration.intersect run.valid prepared enough
  obtain ⟨r, present, rfl⟩ := List.mem_map.mp asked
  obtain ⟨image, sent, projection⟩ := authentic r present
  have report := (run.recorded r.peer).report sent
  obtain ⟨prior, found, lower⟩ := report.covers s p (voters _ voted) later

  obtain ⟨best, member, v, highest, upper, value⟩ :=
    selection proposed present (projection.symm.trans found)
  obtain ⟨disk, saved, atSlot⟩ := authentic best member
  obtain ⟨accepted, earlier⟩ := ((run.recorded best.peer).report saved).origin s v (atSlot.trans highest)
  exact ⟨v, run.source best.peer s v accepted, UInt64.le_trans lower upper, earlier, value⟩

theorem preserves {q : Vote α} (chosen : run.Chosen s p) (issued : run.issued s q)
    (later : p.ballot ≤ q.ballot) : p.value = q.value := by
  by_cases equal : p.ballot = q.ballot
  · exact run.owner s p q (run.chosen_issued chosen) issued equal

  obtain ⟨v, prior, lower, upper, same⟩ :=
    run.predecessor chosen issued (UInt64.lt_of_le_of_ne later equal)
  exact (preserves chosen prior lower).trans same.symm
termination_by q.ballot.toNat
decreasing_by exact UInt64.lt_iff_toNat_lt.mp upper

theorem agreement (first : run.Chosen s p) (second : run.Chosen s q) : p.value = q.value := by
  rcases UInt64.le_total p.ballot q.ballot with earlier | earlier
  · exact run.preserves first (run.chosen_issued second) earlier
  · exact (run.preserves second (run.chosen_issued first) earlier).symm

end Execution
end QuorumKit.Paxos.History
