import QuorumKit.Sharding.History.Index
import QuorumKit.Sharding.History.Partition
import QuorumKit.Sharding.Native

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
