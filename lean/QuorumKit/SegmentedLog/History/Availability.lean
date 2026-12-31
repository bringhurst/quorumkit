import QuorumKit.SegmentedLog.History.Replication

/-!
# How many disks must answer after an election?

One online member of the current in-sync set can serve the committed
prefix if the metadata group elects it. Writes need the policy minimum
and a sync on every member of the new set. These are conditions for an
enabled step. The metadata quorum and the disks still have to run it.
-/

namespace QuorumKit.SegmentedLog.Replication.History

variable {α : Type} [DecidableEq α] {policy : Policy} {s t : State α}
  {observed : List (List α)} {epoch leader count : Nat} {action : Action α}

/-- The assignment stays fixed. A metadata change may shrink or grow
its in-sync subset, including after a crash of the previous leader. -/
structure Roster (m : Metadata) : Prop where
  assigned : m.assigned.Nodup
  eligible : m.eligible.Nodup
  subset : m.eligible ⊆ m.assigned

private theorem Roster.step (before : Roster s.metadata) (accepted : s.step policy epoch action = some t) :
    Roster t.metadata := by
  unfold State.step at accepted
  split at accepted
  · contradiction
  cases action with
  | configure =>
    -- Inspect the very proposal that passed the epoch and catch-up checks.
    simp [State.configure, guard, Option.bind_eq_some_iff] at accepted
    obtain ⟨_, _, changed, rfl⟩ := accepted
    unfold Metadata.change at changed
    split at changed <;> try contradiction
    rename_i allowed
    cases changed
    obtain ⟨_, _, _, distinct, members⟩ := allowed
    refine ⟨before.assigned, distinct, fun id present => ?_⟩
    have checked := List.all_eq_true.mp members id present
    exact of_decide_eq_true ((Bool.and_eq_true _ _).mp checked).1
  | crash | restart =>
    cases accepted
    exact before
  | append | fetch | sync | truncate | advance =>
    -- Data operations can only change disk contents or the watermark.
    dsimp only [State.fetch, State.advance] at accepted
    split at accepted <;> cases accepted
    exact before

theorem Run.roster (run : Run policy s observed) : Roster s.metadata := by
  induction run with
  | start opened =>
    simp [State.start, guard, Option.bind_eq_some_iff] at opened
    obtain ⟨distinct, rfl⟩ := opened
    exact ⟨by simpa using distinct, by simpa using distinct, List.Subset.refl _⟩
  | move _ accepted prior => exact prior.step accepted

/-- Construct the smallest legal election. This also covers a group
with a single assigned replica. The leader reads from its own disk. -/
theorem Run.takeover (run : Run policy s observed) (eligible : leader ∈ s.metadata.eligible)
    (online : (s.copies leader).online) :
    ∃ next, s.step policy s.metadata.epoch (.configure leader [leader]) = some next ∧
      next.read = some s.committed := by
  let metadata := { s.metadata with epoch := s.metadata.epoch + 1, leader, eligible := [leader] }
  refine ⟨{ s with metadata }, ?_, ?_⟩
  · have assigned := run.roster.subset eligible
    simp [State.step, Action.addressed, State.configure, online, guard, Metadata.change,
      eligible, assigned, metadata]
  · -- Read through the old high watermark on the candidate's disk.
    have saved := run.survives.1.read_disk eligible
    simp [State.read, State.committed, State.primary, metadata, online] at saved ⊢
    exact saved

/-- No election can skip the old set, even if the proposed roster has
several full disks. The metadata group must still commit the change. -/
theorem Run.can_elect (run : Run policy s observed) :
    (∃ members next, s.step policy s.metadata.epoch (.configure leader members) = some next) ↔
      leader ∈ s.metadata.eligible ∧ (s.copies leader).online := by
  constructor
  · rintro ⟨members, next, step⟩
    simp [State.step, Action.addressed, State.configure, guard, Option.bind_eq_some_iff] at step
    obtain ⟨online, _, changed, _⟩ := step
    unfold Metadata.change at changed
    split at changed <;> try contradiction
    rename_i allowed
    exact ⟨allowed.2.1, online⟩
  · rintro ⟨eligible, online⟩
    obtain ⟨next, step, _⟩ := run.takeover eligible online
    exact ⟨[leader], next, step⟩

/-- Passing admission fixes no future reply. Check the policy again
against the current set. A sync has to cover the proposed prefix, even
when the follower has a longer uncommitted suffix. -/
theorem can_advance :
    (∃ next, s.step policy s.metadata.epoch (.advance count) = some next) ↔
      s.metadata.ready policy ∧ s.high < count ∧ count ≤ s.primary.saved.length ∧
      ∀ id ∈ s.metadata.eligible, (s.copies id).online ∧ s.primary.saved.take count <+: (s.copies id).saved := by
  simp [State.step, Action.addressed, State.advance, List.all_eq_true, State.confirms]

end QuorumKit.SegmentedLog.Replication.History
