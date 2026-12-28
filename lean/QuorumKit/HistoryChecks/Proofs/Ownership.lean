import QuorumKit.HistoryChecks.Ownership
import QuorumKit.Specification.Ownership

/-!
# Which changes of authority does replay cover?

Read one row at a time. Test the writer against the grants in force
before applying the row. Check the final set even if nobody writes.
-/

namespace QuorumKit.HistoryChecks.Ownership

def State.active (state : State) (key : Nat) (writer : Writer) : Prop :=
  (key, writer) ∈ state.grants

def Safe (state : State) : List Event → Prop
  | [] => Specification.UniqueOwner state.active
  | event :: tail =>
    state.linked event ∧
    Specification.Ownership state.active (fun key writer => event = .accept key writer) ∧
    Safe (state.apply event) tail

private theorem exclusive (state : State) :
    state.exclusive ↔ Specification.UniqueOwner state.active := by
  simp only [State.exclusive, List.all_eq_true, Bool.or_eq_true, bne_iff_ne, beq_iff_eq]
  constructor
  · intro apart key first second left right
    exact (apart _ left _ right).resolve_left (by simp)
  · rintro unique ⟨key, first⟩ left ⟨other, second⟩ right
    by_cases same : key = other
    · subst other
      exact Or.inr (unique key first second left right)
    · exact Or.inl same

private theorem step (state : State) (event : Event) :
    Specification.Ownership state.active (fun key writer => event = .accept key writer) ↔
      state.exclusive ∧ state.authorized event := by
  rw [exclusive]
  constructor
  · intro safe
    refine ⟨safe.exclusive, ?_⟩
    cases event with
    | accept key writer => exact decide_eq_true (safe.authorized key writer rfl)
    | _ => rfl
  · rintro ⟨apart, granted⟩
    refine ⟨apart, ?_⟩
    rintro key writer rfl
    unfold State.active
    exact of_decide_eq_true granted

private theorem replay_iff (state : State) (index : Nat) (events : List Event) :
    replay state index events = none ↔ Safe state events := by
  induction events generalizing state index with
  | nil => simp [replay, Safe, exclusive]
  | cons event tail later =>
    rw [replay, Safe, step]
    by_cases gap : event = .gap
    · subst event
      cases state.exclusive <;> simp [State.linked]
    · cases state.exclusive <;> cases state.linked event <;> cases state.authorized event <;>
        simp [gap, later]

theorem check_iff (grants : List Grant) (events : List Event) :
    check grants events = none ↔ Safe { grants } events := replay_iff _ _ _

end QuorumKit.HistoryChecks.Ownership
