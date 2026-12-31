import QuorumKit.SegmentedLog.Requests
import QuorumKit.SegmentedLog.Read

/-!
# Which position should the next leader return?

The partition group applies one committed record at a time. The record
carries its idempotency key, payload and log position. Saving that entry
also saves the answer to a retry. The producer can lose every reply.

This policy keeps request results for the life of the log. It pays for
an exact copy of each payload even after consumers lose access to it.
The host must restore the latest committed image before accepting work.
-/

namespace QuorumKit.SegmentedLog

/-- `first` names the oldest segment a consumer can still open. The most
recent result comes first in the journal. Its length counts every append
since offset zero, including records that have expired. -/
structure Journal (Value : Type) where
  first : Segment
  active : Segment
  results : List (AppendRecord Value) := []
  deriving DecidableEq, Repr

namespace Journal

variable {Value : Type} {segment : Segment}

/-- The logical contents a fresh reader can get from the live segments. -/
def live (book : Journal Value) : List (AppendRecord Value) :=
  book.results.reverse.drop book.first.start

/-- Assign the position before sending the frame. Check both outstanding
requests and saved results. The partition leader serializes admission. -/
def issue (book : Journal Value) (writer : Writer segment (AppendRecord Value))
    (sender key : Nat) (payload : Value) :
    Option (Writer segment (AppendRecord Value) × Frame (AppendRecord Value)) := do
  guard (segment = book.active)
  let item := AppendRecord.mk key payload (segment.address writer.issued.length)
  guard (segment.start ≤ book.results.length ∧ book.results.length ≤ item.position.offset)
  guard ((record (book.results ++ writer.issued) item).isSome)

  writer.append sender item

/-- Apply one frame already chosen by the partition group. Recovery
replays these bytes without consulting the current writer's ACK table. -/
def applyFrame (book : Journal Value) (segment : Segment) (index : Nat) (item : AppendRecord Value) :
    Option (Journal Value) := do
  guard (segment.lineage = book.first.lineage ∧ segment = book.active)
  guard (item.position = segment.address index ∧ item.position.offset = book.results.length)
  let results ← record book.results item
  return { book with results }

/-- The current leader presents its cumulative ACKs through `writer`.
Take the bytes from the frame those ACKs cover. A request on a new
connection cannot substitute a different payload at this step. -/
def commit (book : Journal Value) (writer : Writer segment (AppendRecord Value)) (index : Nat) :
    Option (Journal Value × AppendRecord Value) := do
  guard (index < writer.committed)

  let item ← writer.issued[index]?
  let next ← book.applyFrame segment index item
  return (next, item)

/-- The metadata group publishes the link first. The partition group
then switches writers. Reconcile any extra records chosen at seal time
before this step so every published offset has a saved result. -/
def roll [DecidableEq Value] (book : Journal Value) (expected : Segment)
    (entry : Entry (AppendRecord Value)) : Option (Journal Value) := do
  let .sealed records (some next) := entry | none
  guard (expected = book.active ∧ next.valid)
  guard (next = expected.successor records.length next.writer next.copies)
  guard (next.start = book.results.length)
  guard (book.results.reverse.drop expected.start = records)
  return { book with active := next }

/-- Apply the published seal of the oldest live segment. Check the whole
link, including the segment number, since an empty segment uses no offsets.
The host commits this update before reclaiming any copy. -/
def expire [DecidableEq Value] (book : Journal Value) (expected : Segment)
    (entry : Entry (AppendRecord Value)) : Option (Journal Value) := do
  let .sealed records (some next) := entry | none
  guard (expected = book.first ∧ next.lineage = expected.lineage ∧ next.number = expected.number + 1)
  guard (next.start = expected.start + records.length ∧ next.start ≤ book.results.length)
  -- The host reads the committed link. Check the assignment carried by
  -- that link against the one we installed if it reaches the active end.
  guard (next.valid ∧ next.generation = expected.generation)
  guard (next.number = book.active.number → next = book.active)
  guard (next.number ≤ book.active.number ∧ records.isPrefixOf book.live)
  return { book with first := next }

end Journal
end QuorumKit.SegmentedLog
