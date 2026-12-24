import QuorumKit.Raft.Log

/-!
# Prefixes through a log repair

A leader sends some of its entries after a previous index. The receiver
keeps its log if it already has the batch. When the receiver replaces a
suffix, its new log must be a prefix of the sender's log. This needs more
than a term comparison. The receiver's prefix through the previous index
must match the sender's, and each pair of compared entries with equal
terms must carry equal commands.
-/

namespace QuorumKit.Raft.History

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

/-- An incoming prefix already on disk leaves the suffix untouched. -/
theorem mergeSuffix_keeps_prefix {Entry : Type} (termOf : Entry → UInt64) (committed : Nat)
    {incoming old : List Entry} (alreadyThere : incoming <+: old) :
    mergeSuffix termOf committed old incoming = some old := by
  obtain ⟨rest, rfl⟩ := alreadyThere
  induction incoming generalizing committed with
  | nil => simp [mergeSuffix]
  | cons head incoming ih => simp [mergeSuffix, ih]

/-- When the request covers commit and differs from the local log, the
first conflict starts past commit. The merged log is the incoming log.
Term equality must identify the same entry at every compared position. -/
theorem mergeSuffix_replaces_at_conflict {Entry : Type} (termOf : Entry → UInt64)
    {old incoming : List Entry} {committed : Nat} (covered : committed ≤ incoming.length)
    (prefixEq : old.take committed = incoming.take committed) (shared : TermsIdentify termOf old incoming)
    (changed : ¬ incoming <+: old) : mergeSuffix termOf committed old incoming = some incoming := by
  induction incoming generalizing old committed with
  | nil => exact (changed List.nil_prefix).elim
  | cons first incoming ih =>
    cases old with
    | nil =>
      have empty : committed = 0 := by
        cases committed <;> simp_all
      simp [mergeSuffix, empty]
    | cons oldFirst old =>
      by_cases same : termOf oldFirst = termOf first
      · have equal := shared 0 oldFirst first rfl rfl same
        subst oldFirst
        have inside : committed.pred ≤ incoming.length := by
          simp only [List.length_cons] at covered
          rw [Nat.pred_eq_sub_one]
          omega
        have restEq : old.take committed.pred = incoming.take committed.pred := by
          cases committed <;> simp_all
        have rest : TermsIdentify termOf old incoming :=
          fun offset x y before sent term => shared (offset + 1) x y before sent term
        have replaced := ih inside restEq rest (fun tail => changed (List.cons_prefix_cons.mpr ⟨rfl, tail⟩))
        simpa [mergeSuffix] using congrArg (Option.map (first :: ·)) replaced
      · have empty : committed = 0 := by
          cases committed with
          | zero => rfl
          | succ count =>
            have head := (List.cons.inj (show oldFirst :: old.take count = first :: incoming.take count from prefixEq)).1
            exact (same (congrArg termOf head)).elim
        simp [mergeSuffix, same, empty]

/-- A request from a log that agrees with the protected prefix cannot
remove it. If the batch ends inside the prefix, it only matches entries.
If the batch ends later, the accepted merge covers the entire prefix. -/
theorem mergeAfter_keeps_shared_prefix {Entry : Type} (termOf : Entry → UInt64)
    (cut committed count : Nat) {localEntries sender merged common : List Entry}
    (cutFits : cut ≤ sender.length) (beforeCut : localEntries.take cut = sender.take cut)
    (shared : TermsIdentify termOf localEntries sender)
    (localHas : common <+: localEntries) (senderHas : common <+: sender ∨ sender <+: common)
    (ok : mergeAfter termOf cut committed localEntries ((sender.drop cut).take count) = some merged) :
    common <+: merged := by
  let batch := (sender.drop cut).take count
  let through := cut + batch.length
  have throughFits : through ≤ sender.length := by
    simp only [through, batch, List.length_take, List.length_drop]
    omega

  by_cases short : through ≤ common.length
  · have sentInCommon : sender.take through <+: common := by
      rcases senderHas with longer | shorter
      · apply List.prefix_of_prefix_length_le (List.take_prefix _ _) longer
        rwa [List.length_take_of_le throughFits]
      · exact (List.take_prefix _ _).trans shorter

    have matchThrough := List.prefix_iff_eq_take.mp (sentInCommon.trans localHas)
    rw [List.length_take_of_le throughFits] at matchThrough
    have isBatch : (sender.take through).drop cut = batch := by
      rw [List.drop_take, show through - cut = batch.length from Nat.add_sub_cancel_left ..]
      exact (List.prefix_iff_eq_take.mp (List.take_prefix count (sender.drop cut))).symm
    have alreadyThere : batch <+: localEntries.drop cut := by
      rw [← isBatch, matchThrough, List.drop_take]
      exact List.take_prefix _ _

    -- Matching never truncates, even when the input ends before the old
    -- tip. Keep the old log instead of shortening it to the batch length.
    have fits : cut ≤ localEntries.length := Nat.le_trans (by dsimp [through] at short; omega) localHas.length_le
    rw [mergeAfter, ite_eq_right (Nat.not_lt_of_ge fits), mergeSuffix_keeps_prefix termOf _ alreadyThere] at ok
    simp only [Option.map_some, List.take_append_drop, Option.some.injEq] at ok
    exact ok ▸ localHas
  · have senderLong : common <+: sender := by
      rcases senderHas with longer | shorter
      · exact longer
      · exact (short (Nat.le_trans throughFits shorter.length_le)).elim
    have included : common <+: sender.take through := by
      apply List.prefix_of_prefix_length_le senderLong (List.take_prefix _ _)
      rw [List.length_take_of_le throughFits]
      exact Nat.le_of_lt (Nat.lt_of_not_ge short)
    exact included.trans (mergeAfter_from_one termOf cut committed count localEntries sender merged beforeCut shared ok).2

end QuorumKit.Raft.History
