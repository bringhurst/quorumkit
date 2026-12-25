import Init.Omega

/-!
# Versioned values and fencing

This model describes an application that applies commands in log order.
One request per client can be retried. A conditional change increments the
revision without wrapping. An external resource persists the highest
installed fence and compares each write's token to that fence.
-/

namespace QuorumKit.Recipes

structure Revision where
  number : Nat
  value : String

structure Outcome where
  changed : Bool
  current : Revision

structure Receipt where
  sequence : Nat
  expected : Nat
  value : String
  outcome : Outcome

structure Cell where
  current : Revision
  receipt : Nat → Option Receipt

structure Update where
  client : Nat
  sequence : Nat
  expected : Nat
  value : String

private def attempt (limit : Nat) (cell : Cell) (request : Update) : Cell × Option Outcome :=
  let changed := decide (request.expected = cell.current.number ∧ cell.current.number < limit)
  let next := if changed then ⟨cell.current.number + 1, request.value⟩ else cell.current
  let outcome := ⟨changed, next⟩
  let receipt := ⟨request.sequence, request.expected, request.value, outcome⟩
  ({ current := next
     receipt := fun client => if client = request.client then some receipt else cell.receipt client }, some outcome)

/-- One client submits its next request only after it has the last reply. -/
def apply (limit : Nat) (cell : Cell) (request : Update) : Cell × Option Outcome :=
  match cell.receipt request.client with
  | some receipt =>
    if request.sequence = receipt.sequence then
      if request.expected = receipt.expected ∧ request.value = receipt.value then
        (cell, some receipt.outcome)
      else
        (cell, none)
    else if request.sequence = receipt.sequence + 1 then
      attempt limit cell request
    else
      (cell, none)
  | none =>
    if request.sequence = 1 then attempt limit cell request else (cell, none)

/-- An identical retry of the most recent command returns its result. -/
theorem apply_retry (limit : Nat) (cell : Cell) (request : Update) (previous : Receipt)
    (recorded : cell.receipt request.client = some previous) (same : request.sequence = previous.sequence)
    (fields : request.expected = previous.expected ∧ request.value = previous.value) :
    apply limit cell request = (cell, some previous.outcome) := by
  simp [apply, recorded, same, fields]

/-- Reusing the last command number with different fields has no effect. -/
theorem apply_conflict (limit : Nat) (cell : Cell) (request : Update) (previous : Receipt)
    (recorded : cell.receipt request.client = some previous) (same : request.sequence = previous.sequence)
    (fields : ¬(request.expected = previous.expected ∧ request.value = previous.value)) :
    apply limit cell request = (cell, none) := by
  simp [apply, recorded, same, fields]

/-- Each new reply records the sequence and outcome in the same state. A
retry of the command then yields the same reply and leaves state alone. -/
theorem apply_repeat (limit : Nat) (cell : Cell) (request : Update) (next : Cell) (outcome : Outcome)
    (result : apply limit cell request = (next, some outcome)) :
    apply limit next request = (next, some outcome) := by
  unfold apply at result
  split at result
  · rename_i previous recorded
    split at result
    · rename_i same
      split at result
      · rename_i fields
        cases result
        exact apply_retry limit cell request previous recorded same fields
      · cases result
    · split at result
      · simp only [attempt] at result
        cases result
        simp [apply]
      · cases result
  · split at result
    · simp only [attempt] at result
      cases result
      simp [apply]
    · cases result

/-- A request older than the last receipt cannot change state. -/
theorem apply_old (limit : Nat) (cell : Cell) (request : Update) (previous : Receipt)
    (recorded : cell.receipt request.client = some previous) (older : request.sequence < previous.sequence) :
    apply limit cell request = (cell, none) := by
  have different : request.sequence ≠ previous.sequence := by omega
  have notNext : request.sequence ≠ previous.sequence + 1 := by omega
  simp [apply, recorded, different, notNext]

/-- A failed comparison leaves the value unchanged. A retry can still return
an earlier receipt. -/
theorem apply_mismatch (limit : Nat) (cell : Cell) (request : Update)
    (different : request.expected ≠ cell.current.number) :
    (apply limit cell request).1.current = cell.current := by
  have unchanged : (attempt limit cell request).1.current = cell.current := by
    simp [attempt, different]
  unfold apply
  split
  · split
    · split <;> rfl
    · split
      · exact unchanged
      · rfl
  · split
    · exact unchanged
    · rfl

private theorem attempt_revision (limit : Nat) (cell : Cell) (request : Update) :
    (attempt limit cell request).1.current.number = cell.current.number ∨
    (attempt limit cell request).1.current.number = cell.current.number + 1 := by
  simp only [attempt]
  split
  · exact Or.inr rfl
  · exact Or.inl rfl

/-- The revision changes only by a single step. Old tokens never become
current again, including after updating the cell to an empty value. -/
theorem apply_revision (limit : Nat) (cell : Cell) (request : Update) :
    (apply limit cell request).1.current.number = cell.current.number ∨
    (apply limit cell request).1.current.number = cell.current.number + 1 := by
  unfold apply
  split
  · split
    · split <;> exact Or.inl rfl
    · split
      · exact attempt_revision limit cell request
      · exact Or.inl rfl
  · split
    · exact attempt_revision limit cell request
    · exact Or.inl rfl

/-- A resource persists `installFence current token` before serving the
new owner. Checking a token and writing must be one atomic operation. -/
def installFence (current token : Nat) : Nat := max current token

def permits (current token : Nat) : Prop := 0 < token ∧ current = token

theorem installFence_monotone (current token : Nat) : current ≤ installFence current token := by
  exact Nat.le_max_left current token

theorem installFence_rejects_old (current token old : Nat) (older : old < token) :
    ¬permits (installFence current token) old := by
  intro permitted
  have installed : token ≤ installFence current token := Nat.le_max_right current token
  rw [permitted.2] at installed
  omega

end QuorumKit.Recipes
