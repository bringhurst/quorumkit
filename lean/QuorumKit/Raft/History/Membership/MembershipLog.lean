import QuorumKit.Raft.Membership

/-!
# Reading voters from the log and snapshot

A replica uses the last configuration entry that survived on disk. If
there is no such entry after the snapshot, it uses the snapshot's
voters. This models the scan after a suffix write and on reopen. Each
log slot here is either a valid decoded configuration or another kind
of entry. Byte decoding and storage errors are outside this scan.
-/

namespace QuorumKit.Raft.History.MembershipLog

/-- Find the configuration entry with the greatest index in this suffix.
The first slot follows `base`. -/
def latest (base : Nat) : List (Option Configuration) → Option Membership
  | [] => none
  | entry :: rest => (latest (base + 1) rest).or (entry.map fun voters => ⟨base + 1, voters⟩)

/-- Reopen from the snapshot and the surviving log. A snapshot at zero
represents the initial voter list when no image has been written. -/
def recover (snapshot : Membership) (log : List (Option Configuration)) : Membership :=
  (latest snapshot.index log).getD snapshot

theorem latest_append (base : Nat) (earlier later : List (Option Configuration)) :
    latest base (earlier ++ later) = (latest (base + earlier.length) later).or (latest base earlier) := by
  induction earlier generalizing base with
  | nil => simp [latest]
  | cons entry rest ih =>
    simp only [List.cons_append, latest, ih, List.length_cons]
    rw [show base + 1 + rest.length = base + (rest.length + 1) by omega]
    cases latest (base + (rest.length + 1)) later <;> rfl

theorem latest_index {base log membership} (found : latest base log = some membership) :
    base < membership.index ∧ membership.index ≤ base + log.length := by
  induction log generalizing base with
  | nil => simp [latest] at found
  | cons entry rest ih =>
    cases newer : latest (base + 1) rest with
    | some newerMembership =>
      have same : newerMembership = membership := by simpa [latest, newer] using found
      subst newerMembership

      -- A later configuration wins. If the tail contains one, carry its position back
      -- through the head of the list.
      obtain ⟨before, after⟩ := ih newer
      simp only [List.length_cons]
      omega
    | none =>
      cases entry with
      | none => simp [latest, newer] at found
      | some voters =>
        have same : (⟨base + 1, voters⟩ : Membership) = membership := by simpa [latest, newer] using found
        subst membership
        simp

/-- The scan names the position and voters of the record it found. -/
theorem latest_at_slot {base log membership} (found : latest base log = some membership) :
    ∃ offset, membership.index = base + offset + 1 ∧ log[offset]? = some (some membership.configuration) := by
  induction log generalizing base with
  | nil => simp [latest] at found
  | cons entry rest ih =>
    cases newer : latest (base + 1) rest with
    | some next =>
      have same : next = membership := by simpa [latest, newer] using found
      subst next
      obtain ⟨offset, index, voters⟩ := ih newer
      exact ⟨offset + 1, by omega, by simpa using voters⟩
    | none =>
      cases entry with
      | none => simp [latest, newer] at found
      | some voters =>
        have same : (⟨base + 1, voters⟩ : Membership) = membership := by simpa [latest, newer] using found
        subst membership
        exact ⟨0, by simp, rfl⟩

theorem recover_index_le (snapshot : Membership) (log : List (Option Configuration)) :
    (recover snapshot log).index ≤ snapshot.index + log.length := by
  unfold recover
  cases found : latest snapshot.index log with
  | none => simp
  | some membership => simpa using (latest_index found).2

/-- With a surviving suffix, take its last configuration or fall back
through the remaining prefix to the snapshot. -/
theorem recover_append (snapshot : Membership) (earlier later : List (Option Configuration)) :
    recover snapshot (earlier ++ later) =
      (latest (snapshot.index + earlier.length) later).getD (recover snapshot earlier) := by
  unfold recover
  rw [latest_append]
  cases latest (snapshot.index + earlier.length) later <;> rfl

/-- A cut at or after the latest configuration does not change the
voters. A cut before it must scan the shorter log. -/
theorem recover_take {snapshot : Membership} {log : List (Option Configuration)} {keep : Nat}
    (fits : keep ≤ log.length) (kept : (recover snapshot log).index ≤ snapshot.index + keep) :
    recover snapshot (log.take keep) = recover snapshot log := by
  have splitLog := recover_append snapshot (log.take keep) (log.drop keep)
  rw [List.take_append_drop, List.length_take, Nat.min_eq_left fits] at splitLog
  cases later : latest (snapshot.index + keep) (log.drop keep) with
  | none => simpa [later] using splitLog.symm
  | some membership =>
    have same : recover snapshot log = membership := by simpa [later] using splitLog
    exact (Nat.not_lt_of_ge (same ▸ kept) (latest_index later).1).elim

/-- The cached configuration can stay when the edit keeps that entry and
only writes data or no-ops. This is the fast path after a suffix write. -/
theorem recover_without_scan {snapshot : Membership} {log written : List (Option Configuration)} {keep : Nat}
    (fits : keep ≤ log.length) (kept : (recover snapshot log).index ≤ snapshot.index + keep)
    (noChange : ∀ entry ∈ written, entry = none) :
    recover snapshot (log.take keep ++ written) = recover snapshot log := by
  have noLatest (base : Nat) : latest base written = none := by
    induction written generalizing base with
    | nil => rfl
    | cons entry rest ih =>
      have head := noChange entry (List.mem_cons_self)
      have tail := ih (fun next member => noChange next (List.mem_cons_of_mem _ member)) (base + 1)
      simp [latest, head, tail]
  rw [recover_append, noLatest]
  exact recover_take fits kept

/-- Compaction moves the fallback to the applied index and its voter
list. Surviving configuration indexes stay at the same log positions. -/
theorem recover_compacted (snapshot : Membership) (log : List (Option Configuration)) (applied : Nat)
    (fits : applied ≤ log.length) :
    let boundary := recover snapshot (log.take applied)
    let index := snapshot.index + applied
    recover ⟨index, boundary.configuration⟩ (log.drop applied) =
      if (recover snapshot log).index ≤ index then ⟨index, boundary.configuration⟩ else recover snapshot log := by
  dsimp only
  have splitLog := recover_append snapshot (log.take applied) (log.drop applied)
  rw [List.take_append_drop, List.length_take, Nat.min_eq_left fits] at splitLog
  cases later : latest (snapshot.index + applied) (log.drop applied) with
  | none =>
    -- Recover the list through the applied position. A snapshot at this position has to
    -- name those voters.
    have same : recover snapshot log = recover snapshot (log.take applied) := by simpa [later] using splitLog
    have inside : (recover snapshot log).index ≤ snapshot.index + applied := by
      rw [same]
      simpa only [List.length_take, Nat.min_eq_left fits] using recover_index_le snapshot (log.take applied)
    simp only [inside, ite_true]
    simp [recover, later]
  | some membership =>
    have same : recover snapshot log = membership := by simpa [later] using splitLog
    have newer : ¬(recover snapshot log).index ≤ snapshot.index + applied := by
      rw [same]
      exact Nat.not_le.mpr (latest_index later).1
    simp only [newer, ite_false]
    rw [same]
    simp [recover, later]

/-- Reopening the compacted log selects the same voters. Only the fallback
index may move to the snapshot. -/
theorem recover_compacted_configuration (snapshot : Membership) (log : List (Option Configuration)) (applied : Nat)
    (fits : applied ≤ log.length) :
    let boundary := recover snapshot (log.take applied)
    (recover ⟨snapshot.index + applied, boundary.configuration⟩ (log.drop applied)).configuration =
      (recover snapshot log).configuration := by
  dsimp only
  rw [recover_compacted snapshot log applied fits]
  by_cases kept : (recover snapshot log).index ≤ snapshot.index + applied
  · simp only [kept, ite_true, recover_take fits kept]
  · simp only [kept, ite_false]

/-- The image uses the voters through the compacted prefix and names
its last slot, even when that slot is a data entry. -/
def snapshotAt (base : Membership) (log : List (Option Configuration)) (applied : Nat) : Membership :=
  ⟨base.index + applied, (recover base (log.take applied)).configuration⟩

/-- Compaction before a cut does not change its voters. The cut counts
from the old base and the physical suffix starts after `applied`. -/
theorem recover_compacted_cut_configuration (base : Membership) (log : List (Option Configuration))
    {applied cut : Nat} (before : applied ≤ cut) (inside : cut ≤ log.length) :
    (recover (snapshotAt base log applied) ((log.drop applied).take (cut - applied))).configuration =
      (recover base (log.take cut)).configuration := by
  have fits : applied ≤ (log.take cut).length := by simpa [List.length_take, Nat.min_eq_left inside] using before
  have preserved := recover_compacted_configuration base (log.take cut) applied fits
  simpa only [snapshotAt, List.take_take, Nat.min_eq_left before, List.drop_take] using preserved

end QuorumKit.Raft.History.MembershipLog
