import QuorumKit.Sharding.Index
import QuorumKit.Sharding.History.Map

/-!
# Can the index skip an owner?

An arc that crosses zero sorts near the front. A key in its high part
has no greater end anywhere in the index. Every other hit uses the
first end strictly greater than the key.
-/

namespace QuorumKit.Sharding
variable {size : Nat} {key : Fin size} {row : Row size}

theorem Arc.xor_eq (arc : Arc size) (key : Fin size) :
    arc.xorContains key = arc.contains key := by
  -- Once we know the order of the three keys, parity is constant. Equal
  -- ends give a full turn. The two key comparisons then cancel each other.
  by_cases a : arc.start < arc.stop <;> by_cases b : key < arc.start <;>
    by_cases c : key < arc.stop <;> simp [xorContains, contains, a, b, c] <;> omega

theorem previous_key (stop : UInt64) :
    (stop - 1).toNat = if stop = 0 then 2^64 - 1 else stop.toNat - 1 := by
  rw [UInt64.toNat_sub, show (1 : UInt64).toNat = 1 from rfl]
  split
  · subst stop
    decide
  · rename_i nonzero
    have positive : stop.toNat ≠ 0 := by
      intro zero
      exact nonzero (UInt64.toNat_inj.mp zero)
    -- For a nonzero stop the word subtraction adds exactly one turn.
    have fits := stop.toNat_lt
    rw [Nat.mod_eq_sub_mod (by omega : 2^64 ≤ 2^64 - 1 + stop.toNat),
      Nat.mod_eq_of_lt (by omega)]
    omega

private theorem first_after {rows : List (Row size)}
    (ordered : rows.Pairwise (fun a b => a.arc.stop < b.arc.stop))
    (apart : rows.Pairwise (fun a b => ¬ a.arc.overlaps b.arc))
    (member : row ∈ rows) (hit : row.arc.contains key) (before : key < row.arc.stop) :
    rows.find? (fun r => key < r.arc.stop) = some row := by
  -- Discard each earlier row. Its end must be at or before the key,
  -- or the row would overlap the owner. Recurse on the sorted suffix.
  induction rows with
  | nil => contradiction
  | cons first rest ih =>
    obtain ⟨lt, sorted⟩ := List.pairwise_cons.mp ordered
    obtain ⟨gap, disjoint⟩ := List.pairwise_cons.mp apart
    rcases List.mem_cons.mp member with rfl | later
    · simp [before]
    · have skip : ¬ key < first.arc.stop := by
        have earlier := lt row later
        have separate := gap row later

        simp only [Arc.overlaps, Bool.or_eq_true, Arc.contains_iff] at separate hit
        omega
      simp [skip, ih sorted disjoint later]

private theorem wraps {rows : List (Row size)}
    (ordered : rows.Pairwise (fun a b => a.arc.stop < b.arc.stop))
    (apart : rows.Pairwise (fun a b => ¬ a.arc.overlaps b.arc))
    (member : row ∈ rows) (hit : row.arc.contains key) (after : row.arc.stop ≤ key) :
    rows.find? (fun r => key < r.arc.stop) = none ∧ rows.head? = some row := by
  cases rows with
  | nil => contradiction
  | cons first rest =>
    have lt := (List.pairwise_cons.mp ordered).1
    have gap := (List.pairwise_cons.mp apart).1
    rcases List.mem_cons.mp member with rfl | later
    -- The high part of a wrapping row leaves no room for a greater end.
    -- Check every other row against the first row's start.
    · refine ⟨List.find?_eq_none.mpr ?_, rfl⟩
      intro other inside
      rcases List.mem_cons.mp inside with rfl | later
      · simpa using after
      · have higher := lt other later
        have separate := gap other later
        simp only [Arc.overlaps, Bool.or_eq_true, Arc.contains_iff, decide_eq_true_eq] at separate hit ⊢
        omega
    · -- An earlier end would lie in the wrapping row's low part. Its
      -- predecessor would belong to both rows, contradicting disjointness.
      have earlier := lt row later
      have separate := gap row later
      simp only [Arc.overlaps, Bool.or_eq_true, Arc.contains_iff] at separate hit
      omega

namespace Index

theorem lookup_eq (index : Index size) (key : Fin size) :
    index.lookup key = index.toCache.lookup key := by
  -- Start with the scan. A hit tells us which end must win the search.
  -- On a miss every candidate fails the final membership check.
  cases scan : index.toCache.lookup key with
  | some owner =>
    obtain ⟨member, hit⟩ := Cache.lookup_iff.mp scan

    have picked : index.candidate key = some owner := by
      unfold candidate
      by_cases before : key < owner.arc.stop
      · rw [first_after index.ordered index.apart member hit before]
        rfl
      · obtain ⟨miss, first⟩ := wraps index.ordered index.apart member hit (by omega)
        rw [miss, first]
        rfl
    simp [lookup, picked, Arc.xor_eq, hit]
  | none =>
    cases picked : index.candidate key with
    | none => simp [lookup, picked]
    | some chosen =>
      -- The candidate comes from the search or from the head on wrap.
      have member : chosen ∈ index.rows := by
        unfold candidate at picked
        cases found : index.rows.find? (fun r => key < r.arc.stop) with
        | some r =>
          rw [found] at picked
          cases picked
          exact List.mem_of_find?_eq_some found
        | none =>
          rw [found] at picked
          obtain ⟨_, first⟩ := List.head?_eq_some_iff.mp (show index.rows.head? = some chosen from picked)
          simp [first]

      have miss := List.find?_eq_none.mp scan chosen member
      simp [lookup, picked, Arc.xor_eq, miss]

/-- Closing the last gap rules out a miss for every key. -/
theorem lookup_complete (index : Index size) (complete : closed index.rows) (key : Fin size) :
    ∃ owner, index.lookup key = some owner := by
  -- The closed chain is a partition map on these same rows. Use its
  -- covering row as the witness for the scan, then rewrite the lookup.
  let table : RangeMap size := ⟨index.toCache, complete⟩
  obtain ⟨owner, hit⟩ := table.covers key
  exact ⟨owner, (lookup_eq index key).trans (Cache.lookup_iff.mpr hit)⟩

theorem overlaps_iff (index : Index size) (query : Arc size) :
    row ∈ index.overlaps query ↔ row ∈ index.rows ∧
      ∃ k, query.contains k ∧ row.arc.contains k := by
  simp [overlaps, Arc.overlap_iff]

theorem overlaps_once (index : Index size) (query : Arc size) :
    (index.overlaps query).Nodup := by
  -- Filtering preserves strict order. A repeated row would end before itself.
  apply List.Pairwise.imp _ (index.ordered.filter _)
  intro a b earlier same
  subst b
  omega

end Index
end QuorumKit.Sharding
