import QuorumKit.Raft.History.Model
import QuorumKit.Raft.Native
import QuorumKit.Raft.Window

/-!
# Reopen after publishing a snapshot

The image is published before the log changes. If the term at its last
index differs from the log, the driver removes the old log from the end.
A crash during removal can leave any prefix of that log. Compaction
publishes the new first index before removing files below it. Reopen
looks only at entries at or above the published first index.

This model describes the log when it is opened after a crash. It assumes
publication made the image durable before any log edit. The caller checks
the image and the log separately. This model does not check their bytes.
-/

namespace QuorumKit.Raft.History.SnapshotRecovery

/-- `base + 1` is the first index visible to the reader. -/
structure Disk where
  base : Nat
  entries : List Entry
  deriving DecidableEq

def Disk.termAt (disk : Disk) (index : Nat) : Option UInt64 :=
  if disk.base < index then disk.entries[index - disk.base - 1]?.map Entry.term else none

def Disk.suffix (disk : Disk) (index : Nat) : List Entry :=
  disk.entries.drop (index - disk.base)

private theorem Disk.suffix_at_end {disk : Disk} {index : Nat} (ends : disk.base + disk.entries.length ≤ index) :
    disk.suffix index = [] := by
  apply List.drop_of_length_le
  omega

/-- Suffix chosen by an install that runs to completion. -/
def Disk.installedSuffix (disk : Disk) (index : Nat) (term : UInt64) : List Entry :=
  -- Try reopening with the image durable and the log still in place. The boundary term
  -- decides whether its suffix can follow the image.
  if disk.termAt index = some term then disk.suffix index else []

/-- What can survive a crash after publication and before serving from the
image. Compaction changes the view of the log when its first index is saved.
If removing obsolete files stops after that, those files are already hidden. -/
inductive Published (disk : Disk) (index : Nat) (term : UInt64) : Disk → Prop where
  | unchanged : Published disk index term disk
  | cut (mismatch : disk.termAt index ≠ some term) (kept : Nat) :
      Published disk index term { disk with entries := disk.entries.take kept }
  | cutAtTip (ends : disk.base + disk.entries.length ≤ index) (kept : Nat) :
      Published disk index term { disk with entries := disk.entries.take kept }
  | compacted : Published disk index term ⟨index, disk.installedSuffix index term⟩

/-- Publishing an install that discards the log can leave an interrupted
cut even when the image matches at the last local entry. -/
theorem Published.install_cut {disk : Disk} {state next : ReplicaState} {committed index term : UInt64}
    (tip : state.hard.lastLogIndex.toNat = disk.base + disk.entries.length)
    (planned : installSnapshot state committed index term (disk.termAt index.toNat) = some (next, false)) (kept : Nat) :
    Published disk index.toNat term { disk with entries := disk.entries.take kept } := by
  rcases installSnapshot_discard_reason state next committed index term _ planned with ends | mismatch
  · exact .cutAtTip (tip ▸ UInt64.le_iff_toNat_le.mp ends) kept
  · exact .cut mismatch kept

/-- The snapshot part of `RecoverLog`. Disagreeing terms or a log that ends
before the snapshot need a verified image before fixing the disk. A matching
boundary can leave the covered entries in place. The returned suffix hides
those entries and starts at the first index after the image. -/
def Disk.recoverSuffix (disk : Disk) (index : Nat) (term : UInt64) (verified : Bool) : Option (List Entry) :=
  if index < disk.base then none
  else if disk.base = index ∨ disk.termAt index = some term then some (disk.suffix index)
  else if verified then some [] else none

private theorem Disk.cut_mismatches {disk : Disk} {index kept : Nat} {term : UInt64}
    (mismatch : disk.termAt index ≠ some term) :
    ({ disk with entries := disk.entries.take kept } : Disk).termAt index ≠ some term := by
  by_cases above : disk.base < index
  · by_cases past : index - disk.base - 1 < kept
    · simpa [Disk.termAt, above, List.getElem?_take_of_lt past] using mismatch
    · have absent : (disk.entries.take kept)[index - disk.base - 1]? = none := by
        rw [List.getElem?_eq_none_iff, List.length_take]
        omega
      simp [Disk.termAt, above, absent]
  · simp [Disk.termAt, above]

/-- A failed reopen can leave the conflicting log shorter again. Each
retry still leaves a prefix of the log from before publication. -/
theorem Published.cut_again {disk before : Disk} {index : Nat} {term : UInt64}
    (prior : Published disk index term before) (beforeImage : before.base < index)
    (mismatch : before.termAt index ≠ some term) (kept : Nat) :
    Published disk index term { before with entries := before.entries.take kept } := by
  cases prior with
  | unchanged => exact .cut mismatch kept
  | cut oldMismatch firstCut =>
      simpa only [List.take_take] using Published.cut oldMismatch (min kept firstCut)
  | cutAtTip ends firstCut =>
      simpa only [List.take_take] using Published.cutAtTip ends (min kept firstCut)
  | compacted => exact (Nat.lt_irrefl index beforeImage).elim

/-- Reopen after any surviving cut makes the same suffix visible as a full
install. This includes a shorter log that no longer reaches the image. -/
theorem Published.recover {disk after : Disk} {index : Nat} {term : UInt64}
    (crashed : Published disk index term after) (advances : disk.base < index) :
    after.recoverSuffix index term true = some (disk.installedSuffix index term) := by
  cases crashed with
  | unchanged =>
      by_cases same : disk.termAt index = some term <;>
        simp [Disk.recoverSuffix, Disk.installedSuffix, Nat.not_lt_of_ge (Nat.le_of_lt advances),
          Nat.ne_of_lt advances, same]
  | cut mismatch kept =>
      have cut := Disk.cut_mismatches (kept := kept) mismatch
      simp [Disk.recoverSuffix, Disk.installedSuffix, Nat.not_lt_of_ge (Nat.le_of_lt advances),
        Nat.ne_of_lt advances, mismatch, cut]
  | cutAtTip ends kept =>
      have before := Disk.suffix_at_end ends
      have after : ({ disk with entries := disk.entries.take kept } : Disk).suffix index = [] := by
        apply Disk.suffix_at_end
        simp only [List.length_take]
        omega
      simp [Disk.recoverSuffix, Disk.installedSuffix, Nat.not_lt_of_ge (Nat.le_of_lt advances), before, after]
  | compacted => simp [Disk.recoverSuffix, Disk.suffix]

/-- The native peer advances its first index after checking the image and
recovering the suffix. A crash on either side of that save must expose
exactly the same entries on the next open. -/
theorem Published.finish_cut {disk after : Disk} {index : Nat} {term : UInt64}
    (crashed : Published disk index term after) (advances : disk.base < index)
    {suffix : List Entry} (checked : after.recoverSuffix index term true = some suffix) :
    Published disk index term ⟨index, suffix⟩ ∧
    (⟨index, suffix⟩ : Disk).recoverSuffix index term true = some suffix := by
  -- Publication fixes which entries survive even if the marker still
  -- names the old first index. Moving it drops zero entries on a retry.
  have same := Option.some.inj (checked.symm.trans (crashed.recover advances))
  subst suffix
  exact ⟨.compacted, by simp [Disk.recoverSuffix, Disk.suffix]⟩

/-- The native edit selects the same suffix that any cut after
publication recovers. The caller reads the term and tip from the same
log view before it calls the planner. -/
theorem Published.recover_native_install {disk after : Disk} {state next : ReplicaState}
    {committed index term : UInt64} {keep : Bool} (tip : state.hard.lastLogIndex.toNat = disk.base + disk.entries.length)
    (planned : Native.install state committed index term ((disk.termAt index.toNat).getD 0) =
      (next, if keep then 2 else 1))
    (advances : disk.base < index.toNat) (published : Published disk index.toNat term after) :
    after.recoverSuffix index.toNat term true = some (if keep then disk.suffix index.toNat else []) := by
  have plan := Native.install_outcome planned
  rw [published.recover advances]
  cases keep with
  | false =>
    rcases installSnapshot_discard_reason state next committed index term _ plan with ends | mismatch
    · have empty := Disk.suffix_at_end (tip ▸ UInt64.le_iff_toNat_le.mp ends)
      simp [Disk.installedSuffix, empty]
    · simp [Disk.installedSuffix, mismatch]
  | true =>
    have matched := (installSnapshot_keeps_tip state next committed index term _ plan).2.2
    simp [Disk.installedSuffix, matched]

/-- Plan the next append after reopening from a published image. The
recovered suffix and expanded log give the same plan once the edit
counts the image entries. Requests below the image need separate handling. -/
theorem Published.plan_after_reopen {disk after : Disk} {index : Nat} {term : UInt64}
    (published : Published disk index term after) (advances : disk.base < index)
    {image : List Entry} (size : image.length = index) (boundary : (image[index - 1]?).map Entry.term = some term)
    (committed : Nat) (request : AppendRequest Entry) (within : index ≤ request.prevIndex) :
    ∃ suffix, after.recoverSuffix index term true = some suffix ∧

      -- Compare the compact disk with a log that still contains every entry in the image.
      -- Both must answer the next append the same way.
      let physical : LogView Entry := ⟨index, term, suffix, committed⟩
      let expanded : LogView Entry := ⟨0, 0, image ++ suffix, committed⟩
      (planAppend Entry.term physical request).map (fun edit =>
        { edit with log := { edit.log with keep := index + edit.log.keep } }) = planAppend Entry.term expanded request := by
  let suffix := disk.installedSuffix index term
  let expanded : LogView Entry := ⟨0, 0, image ++ suffix, committed⟩
  refine ⟨suffix, published.recover advances, ?_⟩
  have last := List.getElem?_append_left (l₁ := image) (l₂ := suffix) (by omega : index - 1 < image.length)
  have atImage : termAt Entry.term expanded (0 + index) = some term := by
    have positive : index ≠ 0 := by omega
    simpa [expanded, termAt, positive, last] using boundary
  have same : logWindow expanded index term = ⟨index, term, suffix, committed⟩ := by
    simp [expanded, logWindow, ← size]
  rw [← same]
  exact planAppend_window Entry.term expanded index term request
    (by simpa [expanded] using within) (by simp [expanded, ← size]) atImage

/-- An append after reopen edits only the physical suffix. A crash can
leave the cut suffix and a part of the new entries. Expanding that
result keeps the image and every entry known committed before the cut. -/
theorem Published.append_cut_after_reopen {disk after : Disk} {index : Nat} {term : UInt64}
    (published : Published disk index term after) (advances : disk.base < index)
    {image : List Entry} (size : image.length = index) (boundary : (image[index - 1]?).map Entry.term = some term)
    {suffix : List Entry} (recovered : after.recoverSuffix index term true = some suffix)
    {committed : Nat} {request : AppendRequest Entry} (within : index ≤ request.prevIndex)
    {edit : AppendEdit} (planned : planAppend Entry.term ⟨index, term, suffix, committed⟩ request = some edit)
    (written : Nat) :
    let expanded := image ++ suffix
    let incoming := (request.entries.drop edit.log.skip).take written
    let diskLog := image ++ (suffix.take edit.log.keep ++ incoming)
    diskLog = expanded.take (index + edit.log.keep) ++ incoming ∧ expanded.take committed <+: diskLog := by
  obtain ⟨opened, suffixEq, plans⟩ := published.plan_after_reopen advances size boundary committed request within
  cases Option.some.inj (suffixEq.symm.trans recovered)
  dsimp only at plans ⊢
  rw [planned] at plans
  have equal : image ++ (suffix.take edit.log.keep ++ (request.entries.drop edit.log.skip).take written) =
      (image ++ suffix).take (index + edit.log.keep) ++ (request.entries.drop edit.log.skip).take written := by
    simp [List.take_add, ← size, List.append_assoc]
  refine ⟨equal, ?_⟩
  rw [equal]
  simpa using planAppend_partial_write_keeps_committed Entry.term
    (⟨0, 0, image ++ suffix, committed⟩ : LogView Entry) request _ plans.symm written

/-- Reopen cannot adopt an unverified image to repair a disagreeing log. -/
theorem Disk.cannot_repair_without_image {disk : Disk} {index : Nat} {term : UInt64}
    (advances : disk.base < index) (mismatch : disk.termAt index ≠ some term) :
    disk.recoverSuffix index term false = none := by
  simp [Disk.recoverSuffix, Nat.not_lt_of_ge (Nat.le_of_lt advances), Nat.ne_of_lt advances, mismatch]

end QuorumKit.Raft.History.SnapshotRecovery
