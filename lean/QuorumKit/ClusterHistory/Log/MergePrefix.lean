import QuorumKit.Log

/-!
# Prefixes through a log repair

A leader sends some of its entries after a previous index. The receiver
keeps its log if it already has the batch. When the receiver replaces a
suffix, its new log must be a prefix of the sender's log. This needs more
than a term comparison. The receiver's prefix through the previous index
must match the sender's, and each pair of compared entries with equal
terms must carry equal commands.
-/

namespace QuorumKit.ClusterHistory

/-- Equal terms at the same offset identify the same whole entry. This
property is an assumption about these two lists. A cluster proof has to
establish it from the history of original writes. -/
def TermsIdentify {Entry : Type} (termOf : Entry → UInt64) (a b : List Entry) : Prop :=
  ∀ (offset : Nat) x y, a[offset]? = some x → b[offset]? = some y → termOf x = termOf y → x = y

/-- The conflict check compares the next entry from each suffix. If its
terms match, the entries are equal by `shared`. If the merge writes from
there, it can use the sender's whole suffix including all those matches. -/
private theorem mergeSuffix_from_one {Entry : Type} (termOf : Entry → UInt64)
    (committed : Nat) (localEntries incoming merged : List Entry)
    (shared : TermsIdentify termOf localEntries incoming)
    (ok : mergeSuffix termOf committed localEntries incoming = some merged) :
    (merged = localEntries ∨ merged = incoming) ∧ incoming <+: merged := by
  induction incoming generalizing committed localEntries merged with
  | nil =>
    simp [mergeSuffix] at ok
    exact ⟨Or.inl ok.symm, List.nil_prefix⟩
  | cons entry incoming ih =>
    cases localEntries with
    | nil =>
      by_cases empty : committed = 0 <;> simp [mergeSuffix, empty] at ok
      exact ⟨Or.inr ok.symm, ok ▸ List.prefix_refl _⟩
    | cons localEntry localEntries =>
      by_cases same : termOf localEntry = termOf entry
      · have head : localEntry = entry := shared 0 _ _ rfl rfl same
        subst localEntry
        simp [mergeSuffix] at ok
        obtain ⟨tail, received, rfl⟩ := ok

        -- The next comparison moves one position forward in both logs.
        have rest : TermsIdentify termOf localEntries incoming :=
          fun offset x y before after eq => shared (offset + 1) x y before after eq
        obtain ⟨origin, covered⟩ := ih committed.pred localEntries tail rest received
        refine ⟨?_, List.cons_prefix_cons.mpr ⟨rfl, covered⟩⟩
        rcases origin with kept | copied
        · exact Or.inl (congrArg (entry :: ·) kept)
        · exact Or.inr (congrArg (entry :: ·) copied)
      · by_cases empty : committed = 0 <;> simp [mergeSuffix, same, empty] at ok
        exact ⟨Or.inr ok.symm, ok ▸ List.prefix_refl _⟩

/-- An accepted repair either keeps the receiver's log or uses an initial
part of the sender's log. The two logs must already agree before the cut,
and every term match inside the batch must name the same command.
In either case the receiver has the sender's prefix through the batch. -/
theorem mergeAfter_from_one {Entry : Type} (termOf : Entry → UInt64)
    (cut committed count : Nat) (localEntries sender merged : List Entry)
    (beforeCut : localEntries.take cut = sender.take cut)
    (shared : TermsIdentify termOf localEntries sender)
    (ok : mergeAfter termOf cut committed localEntries ((sender.drop cut).take count) = some merged) :
    (merged = localEntries ∨ merged <+: sender) ∧
      sender.take (cut + ((sender.drop cut).take count).length) <+: merged := by
  unfold mergeAfter at ok
  split at ok
  · contradiction
  · simp at ok
    obtain ⟨tail, suffix, rfl⟩ := ok

    -- After removing the prefix, a pair of entries still has one common
    -- absolute offset. Both suffix offsets increase by the same cut.
    have rest : TermsIdentify termOf (localEntries.drop cut) ((sender.drop cut).take count) := by
      intro offset x y prior sent same
      simp [List.getElem?_drop] at prior
      simp [List.getElem?_take, List.getElem?_drop] at sent
      exact shared (cut + offset) x y prior sent.2 same

    obtain ⟨origin, covered⟩ := mergeSuffix_from_one termOf _ _ _ tail rest suffix
    constructor
    · rcases origin with kept | copied
      · exact Or.inl (by simp [kept])
      · -- The new log is the shared prefix plus the batch from the sender.
        rw [beforeCut, copied]
        obtain ⟨rest, split⟩ := List.take_prefix count (sender.drop cut)
        exact Or.inr ⟨rest, by rw [List.append_assoc, split, List.take_append_drop]⟩
    · rw [List.take_add, ← beforeCut]
      have batchLength : (sender.drop cut).take ((sender.drop cut).take count).length =
          (sender.drop cut).take count := by
        rw [List.length_take, ← List.take_take, List.take_length]
      rw [batchLength]
      exact (List.prefix_append_right_inj _).mpr covered

end QuorumKit.ClusterHistory
