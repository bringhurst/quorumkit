import QuorumKit.Paxos.History.Steps
import QuorumKit.Paxos.History.Log

/-!
# Where did a vote come from?

B accepts Steve just as A crashes. Look for the same vote at the owner
of its ballot. Find the table A froze and project every row onto this
slot. This gives the inputs to the agreement proof, including after a
later prepare has overwritten both disks.
-/

namespace QuorumKit.Paxos.History
open State

variable {α : Type} [DecidableEq α] {group : Configuration} {state next : State α}

/-- Keep the owner's vote and its prepare evidence together. -/
private def Justified (group : Configuration) (state : State α) (s : Slot) (v : Vote α) : Prop :=
  state.Issued group s v ∧ ∃ rows fresh, state.Genuine v.ballot rows ∧
    propose group v.ballot (project rows v.ballot s) fresh = some v

private theorem Justified.keep {s : Slot} {v : Vote α} (old : Justified group state s v)
    (event : Step group state next) : Justified group next s v := by
  obtain ⟨sent, rows, fresh, genuine, selected⟩ := old
  exact ⟨event.votes _ sent, rows, fresh, event.genuine genuine, selected⟩

omit [DecidableEq α] in
/-- Saving one vote creates just one possible new observation. -/
private theorem saved_vote {peer p : Peer} {s i : Slot} {v w : Vote α} {disk : Acceptor α}
    (saved : (s, v) ∈ ((state.vote peer i w disk).logs p).votes) :
    (s, v) ∈ (state.logs p).votes ∨ (s = i ∧ v = w) := by
  by_cases same : p = peer
  · subst p
    simpa [vote, or_comm] using saved
  · exact Or.inl (by simpa [vote, same] using saved)

private theorem Reached.justified (run : Reached group state) {p : Peer} {s : Slot} {v : Vote α}
    (saved : (s, v) ∈ (state.logs p).votes) : Justified group state s v := by
  induction run generalizing p with
  | start => contradiction
  | @step before after prior event ih =>
    cases event with
    | promise peer b disk member sent persisted =>
      have old : (s, v) ∈ (before.logs p).votes := by
        by_cases same : p = peer <;> simpa [promise, same] using saved
      exact (ih old).keep (.promise peer b disk member sent persisted)
    | freeze b rows waiting distinct enough own delivered =>
      exact (ih (p := p) saved).keep (.freeze b rows waiting distinct enough own delivered)
    | restart peer => exact (ih (p := p) saved).keep (.restart peer)
    | accept peer i w disk member sent persisted =>
      have event := Step.accept (group := group) (state := before) peer i w disk member sent persisted
      rcases saved_vote saved with old | ⟨rfl, rfl⟩
      · exact (ih old).keep event
      · -- A follower can only copy a vote the owner has already saved.
        exact (ih sent).keep event
    | issue i w disk rows fresh positive leader selected persisted =>
      have event := Step.issue (group := group) (state := before) i w disk rows fresh
        positive leader selected persisted
      rcases saved_vote saved with old | ⟨rfl, rfl⟩
      · exact (ih old).keep event
      · refine ⟨?_, rows, fresh, event.genuine (prior.frozen leader), selected⟩
        simp [Issued, vote]

/-- Every finite run of the step model meets the agreement premises. -/
def Reached.execution (run : Reached group state) : Execution α where
  config := group
  valid := run.valid
  logs := state.logs
  recorded := run.recorded
  issued := state.Issued group
  owner := by
    intro s p q first second same
    unfold Issued at first second
    rw [same] at first
    exact congrArg Vote.value ((run.recorded _).one_vote first second same)
  source := fun _ _ _ saved => (run.justified saved).1
  prepare := by
    intro s v issued
    obtain ⟨_, rows, fresh, genuine, selected⟩ := run.justified issued
    refine ⟨project rows v.ballot s, fresh, ?_, selected⟩
    intro r member
    obtain ⟨row, sent, rfl⟩ := List.mem_map.mp member
    exact ⟨row.2, genuine row sent, rfl⟩

end QuorumKit.Paxos.History
