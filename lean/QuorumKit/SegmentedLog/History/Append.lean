import QuorumKit.SegmentedLog.History.Host
import QuorumKit.Specification.Append

/-!
# Does Alice get the same position after recovery?

Map the partition journal to the request IDs, payloads and positions the
caller can observe. Follow an applied frame through all later commands.
Use the host projection to include lost packets, snapshots, restarts and
replay in the same guarantee.
-/

namespace QuorumKit.SegmentedLog.History
open Batch (Bytes Record)

private def position (address : Address) : Specification.Position :=
  ⟨address.lineage, address.offset⟩

def result (item : Record) : Specification.AppendResult := ⟨item.request, position item.position⟩

/-- For a complete fresh read the host has to present all live pages at
one barrier. Expiration needs only the current first segment. The saved
history includes the original bytes even when the first segment moves. -/
def view (book : Journal Bytes) : Specification.LogView Bytes where
  log := book.first.lineage
  start := book.first.start
  history := book.results.reverse.map fun item => (item.request, item.value)
  lookup key bytes := match retry book.results (some key) bytes with
    | .committed pos => some (position pos)
    | _ => none
  reads offset count data := ∃ pages records, Page.collect book.first pages = some book.live ∧
    read book.first pages offset count = .records records ∧ data = records.map AppendRecord.value
  expired offset start := read (Value := Record) book.first [] offset 1 = .expired start

variable {before saved later : Journal Bytes} {segment : Segment} {writer : Writer segment Record}
  {index : Nat} {item : Record}

/-- The lookup table puts the newest result first. Reverse it to see
each append extend the logical log on the right. Only expiration moves
the first readable offset. -/
theorem Continues.extends_view (changes : Continues saved later) :
    (view saved).history <+: (view later).history ∧ (view saved).start ≤ (view later).start := by
  induction changes with
  | now => exact ⟨List.prefix_refl _, Nat.le_refl _⟩
  | save _ step ih =>
    have fact := committed_frame step
    refine ⟨ih.1.trans ?_, Nat.le_trans ih.2 ?_⟩
    · simp [view, fact.extendsBook]
    · simp [view, fact.same]
  | roll _ step ih =>
    obtain ⟨first, same, _⟩ := roll_fences step
    simpa [view, first, same] using ih
  | expire _ step ih =>
    obtain ⟨same, _, advances, _⟩ := expire_prefix step
    exact ⟨by simpa [view, same] using ih.1, Nat.le_trans ih.2 advances⟩

/-- A reply is optional. The saved frame already fixes the result. -/
theorem Continues.guarantee (changes : Continues saved later)
    (fact : Committed before saved writer index item) :
    Specification.AppendGuarantee (result item) item.value (view saved) (view later) := by
  obtain ⟨_, original, atOffset, _⟩ := Continues.preserves .now fact
  obtain ⟨_, current, _, answer⟩ := changes.preserves fact
  obtain ⟨grows, advances⟩ := changes.extends_view

  refine ⟨⟨original.symm, current.symm⟩, ?_, grows, advances, ?_, ?_, ?_⟩
  · simp only [view, result, position, List.getElem?_map, atOffset]
    rfl
  · intro bytes pos
    by_cases same : item.value = bytes
    · simp [view, answer bytes, same, result, eq_comm]
    · simp [view, result, answer bytes, same, Ne.symm same]
  · rintro offset count page ⟨pages, records, complete, returned, rfl⟩ i requested address
    -- The returned record belongs to the physical page at this absolute
    -- offset. Project away its request ID only after recovering it.
    have readBack := changes.served fact complete returned address requested
    simp [readBack]
  · intro start
    -- A cursor before the log start expires before any page is opened.
    by_cases gone : item.position.offset < later.first.start <;>
      simp [view, result, position, read, Page.collect, gone, eq_comm]

end QuorumKit.SegmentedLog.History

namespace QuorumKit.SegmentedLog.Host
open Batch (Bytes Record)
open History (Continues result view)

/-- Start just after the partition applied an append. Every later
callback sequence preserves the caller contract. Recovery may be the
first process to return the saved position to the producer. -/
theorem Execution.guarantee {origin : Nat} {r t : Replica} {events : List Event}
    {before : Journal Bytes} {segment : Segment} {writer : Writer segment Record}
    {index : Nat} {item : Record} (execution : Execution origin r events t)
    (aligned : Aligned origin r) (save : before.commit writer index = some (r.state.book, item)) :
    Specification.AppendGuarantee (result item) item.value (view r.state.book) (view t.state.book) := by
  obtain ⟨_, entries, chosen⟩ := execution.project aligned
  exact (chosen.continues .now).guarantee (History.committed_frame save)

/-- Connect one storage replica to the partition callbacks. Instantiate
this for any member of the assignment. The host authenticates the ACKs
and preserves the synced data and marker. The index and trailing bytes
can be left over from an interrupted write. -/
theorem Execution.from_disk {origin : Nat} {r t : Replica} {events : List Event}
    {before : Journal Bytes} {segment : Segment} {writer : Writer segment Record}
    {index peer : Nat} {item : Record} {disk : Disk segment peer Record}
    {sent : Nat → List Ack} {reports : List (Report Record)} {files : Batch.Files}
    (member : peer ∈ segment.copies) (delivery : History.Run writer.issued disk (sent peer) reports)
    (heard : History.Backed writer fun ack => ack ∈ sent ack.sender)
    (synced : Batch.prepare disk = some files) (tail : Bytes) (stale : List Nat)
    (save : before.commit writer index = some (r.state.book, item))
    (execution : Execution origin r events t) (aligned : Aligned origin r) :
    Specification.AppendResults.Issued index segment.copies writer.counts ∧
    (∃ loaded offsets, Batch.recover segment peer { files with data := files.data ++ tail, index := stale } =
      some (loaded, offsets) ∧ loaded.saved[index]? = some item) ∧
    Specification.AppendGuarantee (result item) item.value (view r.state.book) (view t.state.book) := by
  have fact := History.committed_frame save
  -- The disk witness refers to the segment-local index. The caller
  -- contract uses the absolute position taken from that same frame.
  exact ⟨History.all_copies_saved fact.valid fact.covered,
    ⟨_, _, Batch.reopened synced tail stale, fact.recovered member delivery heard⟩,
    execution.guarantee aligned save⟩

end QuorumKit.SegmentedLog.Host
