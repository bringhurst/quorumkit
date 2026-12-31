import QuorumKit.SegmentedLog.History.Directory
import QuorumKit.SegmentedLog.Read

/-!
# Does each record keep its offset across a segment roll?

First check what each disk can contribute. Then follow the successor
links. Induction on the remaining pages puts each local index at its
absolute log offset. Slicing the result changes only the reader's base.
-/

namespace QuorumKit.SegmentedLog.History

variable {Value : Type} {segment : Segment} {peer : Nat} {disk : Disk segment peer Value}
  {writer : Writer segment Value} {page : Page Value} {entry : Entry Value} {current : Segment}

theorem fresh_page (intact : disk.saved <+: writer.issued)
    (loaded : Page.fresh current entry writer disk = some page) :
    current = segment ∧ entry = .active ∧ page.records = writer.issued.take writer.committed := by
  simp [Page.fresh] at loaded
  obtain ⟨_, readOk, rfl⟩ := loaded
  exact fresh intact readOk

/-- The host authenticates the count as one the writer committed. A
lagging follower can have fewer records. It cannot expose a later one. -/
theorem follower_page {count : Nat} (intact : disk.saved <+: writer.issued) (known : count ≤ writer.committed)
    (loaded : Page.follower current entry count disk = some page) :
    current = segment ∧ entry = .active ∧ page.records <+: writer.issued.take writer.committed := by
  cases entry <;> simp only [Page.follower, reduceCtorEq] at loaded
  split at loaded <;> simp at loaded
  rename_i checked
  subst page
  exact ⟨checked.1, rfl, List.prefix_take_iff.mpr
    ⟨(List.take_prefix _ _).trans intact, Nat.le_trans (List.length_take_le _ _) known⟩⟩

theorem sealed_page [DecidableEq Value] {records copy : List Value} {next : Option Segment}
    (loaded : Page.sealed segment (.sealed records next) copy = some page) :
    page.records = records ∧ page.next = next := by
  simp [Page.sealed] at loaded
  obtain ⟨_, readOk, rfl⟩ := loaded
  exact ⟨verified readOk, rfl⟩

variable {pages : List (Page Value)} {data result : List Value} {first : Segment}

/-- Every page contributes exactly its records, in order and at the
position given by the seal. A zero-length page contributes no offsets. -/
theorem collected (ok : Page.collect first pages = some data) :
    data = pages.flatMap Page.records ∧ ∀ p ∈ pages,
      p.segment.lineage = first.lineage ∧ first.start ≤ p.segment.start ∧
      ∀ i < p.records.length, data[p.segment.start + i - first.start]? = p.records[i]? := by
  induction pages generalizing first data with
  | nil => simp [Page.collect] at ok
  | cons head rest ih =>
    rw [Page.collect] at ok
    split at ok <;> try contradiction
    rename_i same
    subst first
    cases link : head.next with
    | none =>
      simp [link] at ok
      obtain ⟨rfl, rfl⟩ := ok
      simp
    | some next =>
      simp only [link] at ok
      split at ok <;> simp at ok
      rename_i follows
      obtain ⟨tail, readTail, rfl⟩ := ok
      obtain ⟨all, place⟩ := ih readTail
      obtain ⟨logId, _, start⟩ := follows
      refine ⟨by rw [List.flatMap_cons, all], ?_⟩
      intro p member
      rcases List.mem_cons.mp member with rfl | later
      · refine ⟨rfl, Nat.le_refl _, fun i inside => ?_⟩
        rw [Nat.add_sub_cancel_left, List.getElem?_append_left inside]
      · obtain ⟨origin, after, atIndex⟩ := place p later
        refine ⟨origin.trans logId, by omega, fun i inside => ?_⟩
        -- The head occupies exactly the distance between the two starts.
        rw [List.getElem?_append_right (by omega), ← atIndex i inside]
        congr 1
        omega

/-- Reading from the middle of a segment preserves absolute positions.
The record can come from any later page, including a replacement copy. -/
theorem read_position {offset count localIndex index : Nat}
    (ok : read first pages offset count = .records result) (member : page ∈ pages)
    (inside : localIndex < page.records.length) (requested : index < count)
    (position : offset + index = page.segment.start + localIndex) :
    result[index]? = page.records[localIndex]? := by
  unfold read at ok
  split at ok <;> try contradiction
  rename_i live
  split at ok <;> try contradiction
  rename_i data loaded
  split at ok <;> simp at ok
  subst result

  have atIndex := ((collected loaded).2 page member).2.2 localIndex inside
  rw [List.getElem?_take_of_lt requested, List.getElem?_drop, ← atIndex]
  -- A live start makes the subtraction exact, even at the first record.
  congr 1
  omega

end QuorumKit.SegmentedLog.History
