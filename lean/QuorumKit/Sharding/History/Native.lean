import QuorumKit.Sharding.History.Index
import QuorumKit.Sharding.History.Partition
import QuorumKit.Sharding.Native
import QuorumKit.Sharding.Transfer

/-!
# Does a word mean the same thing on both sides of the call?

Read each unsigned word as its position on the ring. Compare the tests
that run on words with the range operations. The width also needs the
bit that distinguishes a complete turn from zero.
-/

namespace QuorumKit.Sharding.Native

def token (word : UInt64) : Fin (2^64) := ⟨word.toNat, word.toNat_lt⟩
abbrev arc (a b : UInt64) : Arc (2^64) := ⟨token a, token b⟩

private theorem same_token (a b : UInt64) : token a = token b ↔ a = b := by
  simp only [token, Fin.mk.injEq, UInt64.toNat_inj]

theorem contains_eq (a b key : UInt64) :
    contains a b key = (arc a b).contains (token key) := by
  -- Each comparison in the XOR test uses the unsigned order.
  rw [← Arc.xor_eq]
  simp [contains, Arc.xorContains, token, Fin.lt_def, UInt64.lt_iff_toNat_lt]

def row (start stop group generation : UInt64) : Row (2^64) :=
  ⟨arc start stop, group.toNat, generation.toNat⟩

/-- The route check runs before duplicate detection. The request ID and
prior calls have no bearing on the receiving group's authority. -/
theorem allows_eq (start stop group generation term : UInt64) (retired : Bool)
    (key target epoch leaderTerm : UInt64) (id : CallId) (seen : List CallId) :
    allows start stop group generation term retired key target epoch leaderTerm =
      Gate.allows ⟨row start stop group generation, term.toNat, retired, seen⟩
        ⟨id, token key, ⟨target.toNat, epoch.toNat, leaderTerm.toNat⟩⟩ := by
  -- Unpack route equality into three word comparisons. The term matters
  -- only for the same group at the same assignment epoch.
  apply Bool.eq_iff_iff.mpr
  simp [allows, Gate.allows, Gate.route, Row.route, row, contains_eq, UInt64.toNat_inj, and_assoc]

theorem reassign_iff (start stop group generation first last owner epoch nextEpoch : UInt64) :
    canReassign start stop group generation first last owner epoch nextEpoch ↔
      row start stop group generation = row first last owner epoch ∧ generation.toNat < nextEpoch.toNat := by
  -- Endpoints distinguish two ranges served by the same group and epoch.
  simp [canReassign, row, arc, UInt64.toNat_inj, UInt64.lt_iff_toNat_lt, and_assoc]
  rw [same_token, same_token]

/-- A successful comparison against the lookup result meets the directory's
one-range edit rule. The host still has to commit the edit and fence the old writer. -/
theorem reassign_current (table : RangeMap (2^64)) (operation version : Nat)
    (start stop group generation first last owner epoch nextGroup nextEpoch : UInt64)
    (found : table.lookup (token first) = some (row start stop group generation))
    (checked : canReassign start stop group generation first last owner epoch nextEpoch) :
    Edit.current ⟨operation, version, [row first last owner epoch], [row first last nextGroup nextEpoch]⟩ table := by
  -- The old row is in this map. Rewriting by its identity also gives us
  -- the generation against which the native code checked the increase.
  obtain ⟨same, newer⟩ := (reassign_iff ..).mp checked
  have present := (Cache.lookup_iff.mp found).1
  rw [same] at present
  have epochEq : generation.toNat = epoch.toNat := congrArg Row.generation same
  rw [epochEq] at newer

  simp [Edit.current, Edit.shape, row, newer]
  exact present

theorem overlaps_eq (a b c d : UInt64) :
    overlaps a b c d = (arc a b).overlaps (arc c d) := by
  simp only [overlaps, contains_eq, Arc.overlaps, arc]

theorem within_eq (a b c d : UInt64) :
    within a b c d = (arc a b).within (arc c d) := by
  apply Bool.eq_iff_iff.mpr
  simp [within, Arc.within, overlaps_eq, arc]
  rw [same_token]

theorem split_eq (a b cut : UInt64) :
    (arc a b).split (token cut) =
      if canSplit a b cut then some (arc a cut, arc cut b) else none := by
  simp [canSplit, Arc.split, contains_eq, arc]
  have same := same_token cut a
  split <;> split <;> grind

theorem join_eq (a b c d : UInt64) :
    (arc a b).join (arc c d) = if canJoin a b c d then some (arc a d) else none := by
  simp [canJoin, Arc.join, Arc.adjacent, overlaps_eq, arc]
  have same := same_token b c
  split <;> split <;> grind

theorem width_eq (a b : UInt64) :
    (if a = b then 2^64 else (width a b).toNat) = (arc a b).width := by
  have left := a.toNat_lt
  have right := b.toNat_lt
  simp only [width, UInt64.toNat_sub, Arc.width, token, Fin.lt_def]
  by_cases same : a = b
  · subst b
    simp
    omega
  have different := mt UInt64.toNat_inj.mp same
  -- Subtracting the smaller word adds one full turn in toNat_sub.
  by_cases before : a.toNat < b.toNat
  · rw [Nat.mod_eq_sub_mod (by omega : 2^64 - a.toNat + b.toNat ≥ 2^64),
      Nat.mod_eq_of_lt (by omega)]
    simp only [same, before, ↓reduceIte]
    omega
  · rw [Nat.mod_eq_of_lt (by omega : 2^64 - a.toNat + b.toNat < 2^64)]
    simp [same, before]

/-- A proper split has no full-turn child. This is why the two low
words alone determine whether the children have equal widths. -/
private theorem same_width {start stop cut : UInt64} (valid : canSplit start stop cut) :
    width start cut = width cut stop ↔ (arc start cut).width = (arc cut stop).width := by
  have inside := (Bool.and_eq_true _ _).mp valid
  have first : start ≠ cut := by simpa [ne_comm] using inside.2
  have second : cut ≠ stop := by
    have member := inside.1
    rw [contains_eq] at member
    have different : token start ≠ token cut := mt (same_token ..).mp first
    intro same
    subst stop
    -- A proper arc excludes its stop on either side of zero.
    simp only [Arc.contains_iff, arc] at member
    omega

  simp only [← width_eq, first, second, ↓reduceIte, UInt64.toNat_inj]

theorem halves_iff (start stop a b c d : UInt64) :
    halves start stop a b c d ↔ (arc start stop).halve = some (arc a b, arc c d) := by
  rw [Arc.halve_iff]
  change _ ↔ (arc start stop).split (token c) = _ ∧ _
  rw [split_eq]
  by_cases valid : canSplit start stop c
  · -- The split fixes both outer endpoints and both copies of the cut.
    -- Substituting those four words leaves just the width comparison.
    simp only [halves, valid, Bool.and_eq_true, beq_iff_eq, ↓reduceIte, Option.some.injEq,
      Prod.mk.injEq, arc, Arc.mk.injEq, same_token]
    have equal := same_width valid
    grind
  · simp [halves, valid]

/-- An exact source match and a later epoch on each child authorize the
same split as the directory check. The host orders and publishes the edit. -/
theorem split_current (table : RangeMap (2^64)) (operation version : Nat)
    (start stop group epoch a b left first c d right second : UInt64)
    (present : row start stop group epoch ∈ table.rows)
    (shape : halves start stop a b c d) (newer : epoch < first) (later : epoch < second) :
    Edit.current ⟨operation, version, [row start stop group epoch], [row a b left first, row c d right second]⟩ table := by
  have divided := (halves_iff ..).mp shape
  simp [Edit.current, Edit.shape, row, divided, UInt64.lt_iff_toNat_lt.mp newer,
    UInt64.lt_iff_toNat_lt.mp later] at present ⊢
  exact present

/-- Check both old assignments at merge time. A move of either child
invalidates the pair even when the outer endpoints still match. -/
theorem merge_current (table : RangeMap (2^64)) (operation version : Nat)
    (start stop group epoch a b left first c d right second : UInt64)
    (one : row a b left first ∈ table.rows) (two : row c d right second ∈ table.rows)
    (shape : halves start stop a b c d) (newer : first < epoch) (later : second < epoch) :
    Edit.current ⟨operation, version, [row a b left first, row c d right second], [row start stop group epoch]⟩ table := by
  have divided := (halves_iff ..).mp shape
  simp [Edit.current, Edit.shape, row, divided, UInt64.lt_iff_toNat_lt.mp newer,
    UInt64.lt_iff_toNat_lt.mp later] at one two ⊢
  exact ⟨one, two⟩

private theorem round_trip (k : Fin (2^64)) : token k.val.toUInt64 = k := by
  apply Fin.ext
  simp [token]

theorem partition_eq (low index : UInt64) (full : Bool) (p : Partition (2^64))
    (count : p.count = if full then 2^64 else low.toNat) (valid : index.toNat < p.count) :
    arc (cut low full index false) (cut low full index true) = p.arc ⟨index.toNat, valid⟩ := by
  -- Check the two cuts together. The last endpoint goes back to zero.
  simp only [cut, ← count, p.positive, p.fits, and_self, ↓reduceDIte, Bool.toNat_false,
    Bool.toNat_true, Nat.add_zero, arc, round_trip]
  rfl

end QuorumKit.Sharding.Native
