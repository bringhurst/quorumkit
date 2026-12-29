import QuorumKit.Paxos.Checkpoint
import QuorumKit.Paxos.History.Delivery

/-!
# Which copy of the fee book should C fetch?

B saved Alice's receipt after slot 1. A saved it after replaying the
same slot in a higher ballot. Predict what happens if C starts with
B's copy and applies the rest of A's commands. See Chandra, Griesemer
and Redstone, *Paxos Made Live*, §5.5.
-/

namespace QuorumKit.Paxos.History

variable {α σ : Type}

/-- The proof can still see the complete disk. The peer only sees the
votes above its checkpoint. -/
def trim (copy : Checkpoint σ) (full : Acceptor α) : Compact α σ :=
  ⟨copy, full.afterCut copy.cut⟩

namespace trim

variable (full : Acceptor α) (copy incoming : Checkpoint σ)

theorem install :
    (trim copy full).install incoming =
      trim (if copy.cut < incoming.cut then incoming else copy) full := by
  by_cases newer : copy.cut < incoming.cut
  · simp [Compact.install, trim, newer, Acceptor.afterCut]
    funext s
    by_cases live : incoming.cut < s
    · simp [live, Nat.lt_trans newer live]
    · simp [live]
  · simp [Compact.install, trim, newer]

theorem cut : ((trim copy full).install incoming).checkpoint.cut = max copy.cut incoming.cut := by
  rw [install]
  by_cases newer : copy.cut < incoming.cut
  · simp [trim, newer, Nat.max_eq_right (Nat.le_of_lt newer)]
  · simp [trim, newer, Nat.max_eq_left (Nat.le_of_not_lt newer)]

theorem prepare (b : Ballot) :
    (trim copy full).prepare b = (full.prepare b).map (trim copy) := by
  by_cases higher : full.promised < b <;>
    simp [Compact.prepare, trim, Acceptor.prepare, Acceptor.afterCut, higher]

variable [DecidableEq α] {s : Slot} (v : Vote α)

theorem closed (old : s ≤ copy.cut) : (trim copy full).accept s v = none := by
  simp [Compact.accept, trim, Nat.not_lt.mpr old]

/-- Above the cut, check the same promise and previous vote. A successful
save changes just this slot in both representations. -/
theorem accept (live : copy.cut < s) :
    (trim copy full).accept s v = (full.accept s v).map (trim copy) := by
  simp only [Compact.accept, trim, Acceptor.afterCut, live, ↓reduceIte, Acceptor.accept]
  split
  · simp only [Option.map_some, Option.some.injEq]
    congr 2
    funext i
    by_cases here : i = s
    · simp [here, live]
    · simp [here]
  · rfl

end trim

variable [DecidableEq α] {group : Configuration} {state next : State α}
  {update : σ → α → σ} {initial : σ} {a b : Checkpoint σ}

/-- The witness can come from any learner. It has applied every slot
through the cut, including holes filled with no-ops. -/
def Published (group : Configuration) (state : State α) (update : σ → α → σ) (initial : σ)
    (copy : Checkpoint σ) : Prop :=
  ∃ known commands, Delivery group state known commands ∧
    copy = ⟨commands.length, commands.foldl update initial⟩

namespace Published

theorem keep (old : Published group state update initial a) (event : Step group state next) :
    Published group next update initial a := by
  obtain ⟨known, commands, seen, rfl⟩ := old
  exact ⟨known, commands, seen.keep event, rfl⟩

/-- A peer may receive two transfers in either order. The later cut
adds only the intervening commands to the earlier application state. -/
theorem resume (run : Reached group state) (first : Published group state update initial a)
    (last : Published group state update initial b) (earlier : a.cut ≤ b.cut) :
    ∃ tail : List α, a.cut + tail.length = b.cut ∧ tail.foldl update a.state = b.state ∧
      ∀ i value, tail[i]? = some value → ∃ ballot, run.execution.Chosen (a.cut + i + 1) ⟨ballot, value⟩ := by
  obtain ⟨_, left, heard, rfl⟩ := first
  obtain ⟨_, right, later, rfl⟩ := last
  have applied := (later.sound run).2
  obtain ⟨tail, rfl⟩ := run.execution.shorter_prefix (heard.sound run).2 applied earlier
  refine ⟨tail, by simp, by simp [List.foldl_append], ?_⟩
  intro i value found
  apply applied (left.length + i) value
  rw [List.getElem?_append_right (Nat.le_add_right _ _), Nat.add_sub_cancel_left]
  exact found

theorem same_cut (run : Reached group state) (first : Published group state update initial a)
    (second : Published group state update initial b) (equal : a.cut = b.cut) : a = b := by
  obtain ⟨tail, length, replay, _⟩ := resume run first second (Nat.le_of_eq equal)
  have empty : tail = [] := List.length_eq_zero_iff.mp (Nat.add_left_cancel (length.trans equal.symm))
  subst tail
  cases a
  cases b
  rw [Checkpoint.mk.injEq]
  exact ⟨equal, replay⟩

end Published
end QuorumKit.Paxos.History
