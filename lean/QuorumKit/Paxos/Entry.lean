import QuorumKit.Paxos.Ballot

/-!
# Does an empty order finish a read?

The shop fills a hole, sells the empty name and takes a fresh reading.
All three steps occupy slots. Only the sale changes the till. Only the
last step lets the reader go home. See Paxos Made Simple, §3 on holes.
-/

namespace QuorumKit.Paxos

/-- A read carries its original ballot through every takeover. Its slot
and ballot together name one request within this fixed group. -/
inductive Entry (α : Type) where
  | hole
  | command (value : α)
  | barrier (origin : Ballot)
  deriving DecidableEq, Repr

namespace Entry

variable {α σ : Type}

/-- Only the current leader can introduce a marker. A recovered vote
keeps its value, including the original ballot on a marker. -/
def fresh (b : Ballot) : Entry α → Bool
  | .barrier origin => origin == b
  | _ => true

def apply (update : σ → α → σ) (state : σ) : Entry α → σ
  | .command value => update state value
  | _ => state

/-- The learner checks both fields against the reader's ticket. -/
def matchesRead (slot : Slot) (b : Ballot) (position : Slot) : Entry α → Bool
  | .barrier origin => position == slot && origin == b
  | _ => false

theorem matchesRead_iff {slot position : Slot} {b : Ballot} {entry : Entry α} :
    matchesRead slot b position entry = true ↔ position = slot ∧ entry = .barrier b := by
  cases entry <;> simp [matchesRead]

end Entry
end QuorumKit.Paxos
