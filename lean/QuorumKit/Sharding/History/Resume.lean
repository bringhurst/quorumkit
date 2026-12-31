import QuorumKit.Sharding.History.Lineage
import QuorumKit.Sharding.Resume

/-!
# Does a retry still find the parent after the children merge?

Find the log named by the checkpoint. The first window starts at the
checkpoint. All later windows start at zero. Prove that a read follows
these windows in order, then induct over ownership changes. Each new log
adds one window at the end. The first saved result stays in place.
-/

namespace QuorumKit.Sharding
open Specification.AppendResults

variable {size : Nat} {Value : Type} {cursor : Checkpoint} {windows : List Window}
  {path : List LogEnd} {records : List Value}

/-- Decompose the path at the first log with this ID. The upper endpoint
of the first window comes from the seal, even at an empty boundary. -/
theorem Checkpoint.planned (plan : cursor.plan path = some windows) :
    ∃ earlier count later, path = earlier ++ (cursor.log, count) :: later ∧
      (∀ tip ∈ earlier, tip.1 ≠ cursor.log) ∧ cursor.offset ≤ count ∧
      windows = ⟨cursor.log, cursor.offset, count⟩ :: later.map Window.whole := by
  induction path with
  | nil => simp [Checkpoint.plan] at plan
  | cons tip rest ih =>
    obtain ⟨log, count⟩ := tip
    by_cases hit : log = cursor.log
    · subst log
      simp [Checkpoint.plan] at plan
      exact ⟨[], count, rest, rfl, by simp, plan.1, plan.2.symm⟩
    · simp [Checkpoint.plan, hit] at plan
      obtain ⟨earlier, bound, later, rfl, missed, le, rfl⟩ := ih plan
      -- Put the skipped log back on the left of the cursor.
      refine ⟨(log, count) :: earlier, bound, later, rfl, ?_, le, rfl⟩
      intro tip member
      rcases List.mem_cons.mp member with rfl | prior
      · exact hit
      · exact missed tip prior

/-- This also covers any number of empty logs between two records. -/
theorem Checkpoint.extend (plan : cursor.plan path = some windows) (rest : List LogEnd) :
    cursor.plan (path ++ rest) = some (windows ++ rest.map Window.whole) := by
  induction path with
  | nil => simp [Checkpoint.plan] at plan
  | cons tip tail ih =>
    obtain ⟨log, count⟩ := tip
    by_cases hit : log = cursor.log
    · simp [Checkpoint.plan, hit] at plan
      simp [Checkpoint.plan, hit, plan.1, ← plan.2]
    · simp [Checkpoint.plan, hit] at plan ⊢
      exact ih plan

/-- Expand each window only in the proof. The consumer fetches a slice
without building a list of every offset in the log. -/
def Window.positions (window : Window) : List Checkpoint :=
  ((List.range window.stop).drop window.start).map (Checkpoint.mk window.log)

def positions (path : List LogEnd) : List Checkpoint :=
  path.flatMap fun tip => (Window.whole tip).positions

/-- The directory gives each log a fresh ID. A merge can put offset zero
on several logs in the path. Their pairs of log ID and offset differ. -/
private theorem distinct (unique : (path.map Prod.fst).Nodup) : (positions path).Nodup := by
  induction path with
  | nil => exact List.nodup_nil
  | cons tip rest ih =>
    obtain ⟨newId, others⟩ := List.nodup_cons.mp unique
    rw [positions, List.flatMap_cons, List.nodup_append]
    refine ⟨?_, ih others, ?_⟩
    · -- Within one log the offsets increase from zero.
      simp only [Window.positions, Window.whole, List.drop_zero, List.Nodup, List.pairwise_map]
      exact List.nodup_range.imp (fun different same => different (congrArg Checkpoint.offset same))
    · intro a left b right same
      obtain ⟨other, present, found⟩ := List.mem_flatMap.mp right
      obtain ⟨_, _, rfl⟩ := List.mem_map.mp left
      obtain ⟨_, _, rfl⟩ := List.mem_map.mp found
      -- A shared position would repeat the first log ID later in the path.
      exact newId (List.mem_map.mpr ⟨other, present, congrArg Checkpoint.log same.symm⟩)

/-- A successful resume returns exactly the unread suffix, with no
repeated position. The checkpoint can sit just past the last record of
an expired parent. In that case its entire window disappears. -/
theorem Checkpoint.unread (plan : cursor.plan path = some windows) (unique : (path.map Prod.fst).Nodup) :
    (windows.flatMap Window.positions).Nodup ∧
    ∃ earlier count later, path = earlier ++ (cursor.log, count) :: later ∧
      windows.flatMap Window.positions = (positions path).drop ((positions earlier).length + cursor.offset) := by
  have once := distinct unique
  obtain ⟨earlier, count, later, rfl, _, fits, rfl⟩ := Checkpoint.planned plan
  have slice : (⟨cursor.log, cursor.offset, count⟩ :: later.map Window.whole).flatMap Window.positions =
      (positions (earlier ++ (cursor.log, count) :: later)).drop ((positions earlier).length + cursor.offset) := by
    -- First skip complete ancestors. The remaining drop stays inside
    -- the named log because the plan checked its final length.
    unfold positions
    rw [← List.drop_drop, List.flatMap_append, List.drop_append_length]
    simp only [List.flatMap_cons, List.flatMap_map, Window.positions,
      Window.whole, List.drop_zero, List.map_drop]
    rw [List.drop_append_of_le_length (by simpa using fits)]
  exact ⟨slice.symm ▸ once.drop, earlier, count, later, rfl, slice⟩

/-- The host verifies each page against the log at the same barrier.
A successful collection includes exactly the requested slice of each log. -/
theorem Window.collected {fetch : Window → Option (List Value)} (history : Nat → List Value)
    (authentic : ∀ w data, fetch w = some data →
      data = ((history w.log).drop w.start).take (w.stop - w.start))
    (served : collect fetch windows = some records) :
    records = windows.flatMap fun w => ((history w.log).drop w.start).take (w.stop - w.start) := by
  induction windows generalizing records with
  | nil => simpa [collect] using served.symm
  | cons w rest ih =>
    -- A zero-width request returns an empty list without calling fetch.
    by_cases empty : w.stop - w.start = 0
    · simp [collect, guard, empty, Option.bind_eq_some_iff] at served
      simpa [empty] using ih served.2
    · simp [collect, guard, empty, Option.bind_eq_some_iff] at served
      obtain ⟨_, data, read, _, tail, more, rfl⟩ := served
      rw [List.flatMap_cons, ← ih more, authentic w data read]

variable [DecidableEq Value] {lookup : Nat → Lookup Value} {payload : Value}

/-- Every ancestor must have answered before the child can allocate a
new position. A timeout at one ancestor leaves the outcome unknown. -/
theorem fresh_iff : search lookup payload path = .fresh ↔ ∀ tip ∈ path, lookup tip.1 = .absent := by
  induction path with
  | nil => simp [search]
  | cons tip rest ih =>
    obtain ⟨log, count⟩ := tip
    cases report : lookup log <;> simp [search, report, ih]
    split
    · simp
    · split <;> simp

/-- A committed answer has a witness inside a log on this key's path.
The archived bytes have to match the request exactly. -/
theorem found {log offset : Nat} (answer : search lookup payload path = .committed log offset) :
    Reachable path log offset ∧ lookup log = .saved offset payload := by
  induction path with
  | nil => simp [search] at answer
  | cons tip rest ih =>
    obtain ⟨name, count⟩ := tip
    cases report : lookup name with
    | unavailable => simp [search, report] at answer
    | absent =>
      obtain ⟨⟨length, member, fits⟩, saved⟩ := ih (by simpa [search, report] using answer)
      exact ⟨⟨length, List.mem_cons_of_mem _ member, fits⟩, saved⟩
    | saved pos prior =>
      -- A saved position must precede the published end. A conflicting
      -- payload would have returned a conflict in the next branch.
      simp [search, report] at answer
      split at answer
      · contradiction
      · rename_i fits
        split at answer
        · rename_i same
          cases answer
          exact ⟨⟨count, List.mem_cons_self, Nat.lt_of_not_ge fits⟩, by rw [report, same]⟩
        · contradiction

private theorem search_append (known : search lookup payload path ≠ .fresh) (rest : List LogEnd) :
    search lookup payload (path ++ rest) = search lookup payload path := by
  induction path with
  | nil => simp [search] at known
  | cons tip tail ih =>
    obtain ⟨log, count⟩ := tip
    cases report : lookup log <;> simp [search, report] at known ⊢
    exact ih known

namespace Range

/-- Each edge is the per-key inheritance proved by `inherit_split` or
`inherit_merge`. An assignment change that keeps the log needs no edge.
The new tip may grow before the next split. -/
inductive Follows (key : Fin size) (source : Range size) : Range size → Prop where
  | here : Follows key source source
  | handoff {prior next : Range size} (earlier : Follows key source prior)
      (installed : Inherits (prior.finish.path key) (next.past.path key)) : Follows key source next

variable {key : Fin size} {source target : Range size}

theorem Follows.extends_path (changes : Follows key source target) :
    ∃ logs, target.finish.path key = source.finish.path key ++ logs := by
  induction changes with
  | here => exact ⟨[], by simp⟩
  | @handoff prior next _ installed ih =>
    obtain ⟨logs, path⟩ := ih
    -- Preserve the actual log IDs. A child cannot shift the parent's
    -- offsets by prepending the other child's records.
    refine ⟨logs ++ [next.tip], ?_⟩
    unfold Inherits at installed
    rw [← List.append_assoc, ← path, ← installed]
    rfl

theorem Follows.resume (changes : Follows key source target) (inside : target.keys.contains key)
    (plan : source.resume key cursor = some windows) :
    ∃ logs : List LogEnd, target.resume key cursor = some (windows ++ logs.map Window.whole) := by
  obtain ⟨logs, extended⟩ := changes.extends_path
  simp [Range.resume, guard, Option.bind_eq_some_iff] at plan
  exact ⟨logs, by simp [Range.resume, guard, inside, extended, Checkpoint.extend plan.2]⟩

/-- The host restores each ancestor's result table before admission.
New entries in descendant logs cannot hide a saved parent result. -/
theorem Follows.retry (changes : Follows key source target) (inside : target.keys.contains key)
    (was : source.keys.contains key) (request : Nat) (tables : Fin size → Nat → Nat → Lookup Value)
    (known : source.retry key request payload tables ≠ .fresh) :
    target.retry key request payload tables = source.retry key request payload tables := by
  obtain ⟨logs, extended⟩ := changes.extends_path
  simp [Range.retry, was, inside, extended] at known ⊢
  exact search_append known logs

end Range
end QuorumKit.Sharding
