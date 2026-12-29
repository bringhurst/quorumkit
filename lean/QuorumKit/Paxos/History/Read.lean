import QuorumKit.Paxos.History.Marker

/-!
# How much of the fee book must a fresh read see?

Alice has a receipt when Bob asks for the balance. The front desk
proposes a marker for Bob and loses the ballot. Can a new leader put
that marker before Alice's fee? Compare the prefix on her receipt with
the slot where the first leader saved the marker.
-/

namespace QuorumKit.Paxos.History

/-- Zero or more saves and changes of volatile state. Every vote behind an
earlier observation stays in the history. -/
inductive Later {α : Type} [DecidableEq α] (group : Configuration) (start : State α) : State α → Prop where
  | same : Later group start start
  | step {before after} (prior : Later group start before) (event : Step group before after) :
      Later group start after

variable {α : Type} [DecidableEq α] {group : Configuration}

namespace Later
variable {start finish : State α}

theorem reached (events : Later group start finish) (run : Reached group start) : Reached group finish := by
  induction events with
  | same => exact run
  | step _ event ih => exact .step ih event

theorem keep (events : Later group start finish) {known applied}
    (seen : Delivery group start known applied) : Delivery group finish known applied := by
  induction events with
  | same => exact seen
  | step _ event ih => exact ih.keep event

end Later

variable {start finish : State (Entry α)} {i : Nat} {b : Ballot}
  {first last : List (Entry α)} {earlier later : List (Slot × Vote (Entry α))}

/-- Check the disk at the owner just before reserving a slot for this
invocation. No previous learner could already have applied that ticket. -/
theorem Tagged.unseen (run : Tagged group start)
    (unused : (start.logs (State.owner group b)).disk.accepted (i + 1) = none)
    (old : Delivery group start earlier first) : first[i]? ≠ some (.barrier b) := by
  intro printed
  obtain ⟨_, chosen⟩ := (old.sound run.reached).2 i _ printed
  have vote := run.reached.execution.chosen_issued chosen
  have original := run.origin vote rfl
  exact (run.reached.recorded _).unused unused _ original

/-- The first prefix ends before the marker. It can be the prefix behind
any completed write or earlier read. The second prefix is the one the
reader actually applied. It can include more commands in the same step. -/
theorem Tagged.read_after (run : Tagged group start)
    (unused : (start.logs (State.owner group b)).disk.accepted (i + 1) = none)
    (old : Delivery group start earlier first) (events : Later group start finish)
    (answer : Delivery group finish later last) (found : last[i]? = some (.barrier b)) :
    first <+: last.take i := by
  have final := events.reached run.reached
  have left := ((events.keep old).sound final).2
  have right := (answer.sound final).2
  have fits : first.length ≤ i := by
    apply Nat.le_of_not_lt
    intro inside
    obtain ⟨_, prior⟩ := left i first[i] (List.getElem?_eq_getElem inside)
    obtain ⟨_, current⟩ := right i _ found
    have equal : first[i] = .barrier b := final.execution.agreement prior current
    exact run.unseen unused old (List.getElem?_eq_some_iff.mpr ⟨inside, equal⟩)

  have room := (List.getElem?_eq_some_iff.mp found).choose
  have shared := final.execution.shorter_prefix left right (by omega)
  rw [List.prefix_iff_eq_take] at shared ⊢
  simpa [List.take_take, Nat.min_eq_left fits] using shared

/-- The returned state is a replay of all earlier work followed by a
suffix applied during this read. No hole or marker runs the application. -/
theorem Tagged.read_result {σ : Type} (update : σ → α → σ) (initial : σ)
    (run : Tagged group start)
    (unused : (start.logs (State.owner group b)).disk.accepted (i + 1) = none)
    (old : Delivery group start earlier first) (events : Later group start finish)
    (answer : Delivery group finish later last) (found : last[i]? = some (.barrier b)) :
    ∃ tail, last = first ++ tail ∧ last.foldl (Entry.apply update) initial =
      tail.foldl (Entry.apply update) (first.foldl (Entry.apply update) initial) := by
  obtain ⟨tail, split⟩ := (run.read_after unused old events answer found).trans (List.take_prefix i last)
  exact ⟨tail, split.symm, by rw [← split, List.foldl_append]⟩

end QuorumKit.Paxos.History
