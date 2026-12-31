import QuorumKit.Sharding.History.Arc
import QuorumKit.Sharding.Lineage
import QuorumKit.Specification.AppendResults

/-!
# Can a reader find the original position after the merge?

Look up one key at a time. A split copies the same link into both
children. A merge adds a branch. At that branch exactly one of the two
old ranges can contain our key. Follow its entire history.
-/

namespace QuorumKit.Sharding.Range
open Specification.AppendResults

variable {size : Nat} {source west east merged : Range size} {operation first second name : Nat}

theorem children (split : source.divide operation first second = some (west, east)) :
    source.keys.halve = some (west.keys, east.keys) ∧
    west.past = source.finish ∧ east.past = source.finish := by
  cases divided : source.keys.halve with
  | none => simp [divide, divided] at split
  | some pair =>
    obtain ⟨left, right⟩ := pair
    simp [divide, divided, guard] at split
    split at split <;> try contradiction
    simp at split
    obtain ⟨rfl, rfl⟩ := split
    exact ⟨rfl, rfl, rfl⟩

theorem inherit_split (split : source.divide operation first second = some (west, east))
    (key : Fin size) :
    Inherits (source.finish.path key) (west.past.path key) ∧
    Inherits (source.finish.path key) (east.past.path key) := by
  obtain ⟨_, left, right⟩ := children split
  simp [Inherits, left, right]

theorem siblings (joined : west.merge east name = some merged) :
    merged.keys.halve = some (west.keys, east.keys) ∧
    merged.past = .fork west.keys west.finish east.finish := by
  cases adjacent : west.keys.join east.keys with
  | none => simp [merge, adjacent] at joined
  | some keys =>
    simp [merge, adjacent, guard] at joined
    repeat' first | contradiction | split at joined
    rename_i _ halves _
    simp at joined
    subst merged
    exact ⟨halves.1, rfl⟩

theorem inherit_merge (joined : west.merge east name = some merged)
    (key : Fin size) (inside : merged.keys.contains key) :
    (west.keys.contains key ∧ Inherits (west.finish.path key) (merged.past.path key)) ∨
    (east.keys.contains key ∧ Inherits (east.finish.path key) (merged.past.path key)) := by
  obtain ⟨halves, past⟩ := siblings joined
  obtain ⟨either, apart⟩ := Arc.split_keys (Arc.halves halves).1 key
  rcases either.mp inside with left | right
  · exact .inl ⟨left, by simp [Inherits, past, Past.path, left]⟩
  · have outside : ¬ west.keys.contains key := fun left => apart ⟨left, right⟩
    exact .inr ⟨right, by simp [Inherits, past, Past.path, outside]⟩

/-- New charges extend only the new log. The original offset still lies
inside the same seal at the next handoff. -/
theorem survives {key : Fin size} {path : List LogEnd} {log offset : Nat}
    (prior : Reachable path log offset) (inherited : Inherits path (source.past.path key)) :
    Reachable (source.finish.path key) log offset := by
  obtain ⟨length, member, covered⟩ := prior
  refine ⟨length, ?_, covered⟩
  unfold Inherits at inherited
  simp [finish, Past.path, inherited, member]

end QuorumKit.Sharding.Range
