import QuorumKit.Sharding.History.Arc
import QuorumKit.Sharding.Map
import QuorumKit.Specification.Storage

/-!
# Can a full turn miss a key?

Cut the ring just after key 5. Number the tokens 6, 7, …, 15, 0, …, 5
in that order. Every arc that misses 5 steps forward in this list.
Following such arcs cannot bring us back to the first token.
-/

namespace QuorumKit.Sharding
open Specification
variable {size : Nat}

/-- A cache hit describes a route. Admission needs the group's durable state. -/
def Cache.maps (cache : Cache size) (key : Fin size) (row : Row size) : Prop :=
  row ∈ cache.rows ∧ row.arc.contains key

theorem Cache.unique (cache : Cache size) : UniqueOwner cache.maps := by
  intro key firstRow secondRow firstHit secondHit
  have apart := cache.apart
  obtain ⟨firstMember, firstKey⟩ := firstHit
  obtain ⟨secondMember, secondKey⟩ := secondHit

  generalize cache.rows = rows at apart firstMember secondMember
  induction rows with
  | nil => contradiction
  | cons row rest checkRest =>
    obtain ⟨head, tail⟩ := List.pairwise_cons.mp apart
    rcases List.mem_cons.mp firstMember with rfl | restA <;> rcases List.mem_cons.mp secondMember with rfl | restB
    · rfl
    · exact absurd (Arc.overlap_iff.mpr ⟨key, firstKey, secondKey⟩) (head secondRow restB)
    · exact absurd (Arc.overlap_iff.mpr ⟨key, secondKey, firstKey⟩) (head firstRow restA)
    · exact checkRest tail restA restB

theorem Cache.lookup_iff {cache : Cache size} {key : Fin size} {row : Row size} :
    cache.lookup key = some row ↔ cache.maps key row := by
  constructor
  · intro lookupResult
    unfold lookup at lookupResult
    have hit := List.find?_some lookupResult
    exact ⟨List.mem_of_find?_eq_some lookupResult, hit⟩
  · intro owned
    unfold lookup
    cases lookupResult : cache.rows.find? (·.arc.contains key) with
    | none => exact absurd owned.2 (List.find?_eq_none.mp lookupResult row owned.1)
    | some found =>
      have hit := List.find?_some lookupResult
      exact congrArg some (cache.unique key found row ⟨List.mem_of_find?_eq_some lookupResult, hit⟩ owned)

private def rank (key token : Fin size) : Nat :=
  if key < token then token.val else size + token.val

private theorem forward {key : Fin size} {arc : Arc size} (miss : ¬ arc.contains key) :
    rank key arc.start < rank key arc.stop := by
  rw [Arc.contains_iff] at miss
  unfold rank
  split <;> split <;> omega

private theorem missing {key first here : Fin size} {rows : List (Row size)}
    (linked : chain first here rows) (miss : ∀ row ∈ rows, ¬ row.arc.contains key) :
    rank key here ≤ rank key first := by
  induction rows generalizing here with
  | nil =>
    have same : here = first := by simpa [chain] using linked
    exact Nat.le_of_eq (congrArg _ same)
  | cons row rest checkRest =>
    simp only [chain, Bool.and_eq_true, decide_eq_true_eq] at linked
    rw [linked.1]
    exact Nat.le_trans (Nat.le_of_lt (forward (miss row List.mem_cons_self)))
      (checkRest linked.2 (fun nextRow member => miss nextRow (List.mem_cons_of_mem row member)))

theorem RangeMap.covers (table : RangeMap size) : Covers table.maps := by
  intro key
  apply Classical.byContradiction
  intro none
  have miss : ∀ row ∈ table.rows, ¬ row.arc.contains key :=
    fun row member inside => none ⟨row, member, inside⟩
  have turn := table.complete

  generalize table.rows = rows at turn miss
  cases rows with
  | nil => simp [closed] at turn
  | cons row rest =>
    have back := missing (key := key) (rows := rest) (first := row.arc.start)
      (here := row.arc.stop) turn (fun nextRow member => miss nextRow (List.mem_cons_of_mem row member))
    exact Nat.not_lt_of_le back (forward (miss row List.mem_cons_self))

/-- Replacing a row in place leaves every other lookup alone. Read the
same equality backwards for a merge. -/
theorem outside_split (before after : List (Row size)) (parent left right : Row size)
    {cut key : Fin size} (divided : parent.arc.split cut = some (left.arc, right.arc))
    (outside : ¬ parent.arc.contains key) :
    (before ++ parent :: after).find? (·.arc.contains key) =
    (before ++ left :: right :: after).find? (·.arc.contains key) := by
  have neither := mt (Arc.split_keys divided key).1.mpr outside
  simp only [not_or] at neither
  simp [List.find?_append, outside, neither.1, neither.2]

end QuorumKit.Sharding
