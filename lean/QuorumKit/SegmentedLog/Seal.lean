import QuorumKit.SegmentedLog.Active

/-!
# Which copy can close the segment?

C has six records and a seventh in its queue. Stop the writer at C,
drain the queue and save the fence. C may now report seven. If C
lost the queued record on restart, it can report only six.

See Calder et al., Windows Azure Storage, §4.3, on sealing extents.
Here each report includes the records as evidence. The host sends it
only after the fence and data are durable. The metadata group must
commit the result before anyone trims a copy or opens a successor.
-/

namespace QuorumKit.SegmentedLog

structure Report (Value : Type) where
  segment : Segment
  sender : Nat
  records : List Value
  deriving DecidableEq, Repr

variable {segment : Segment} {peer : Nat} {Value : Type}

/-- Run under the disk's append lock after learning the seal intent.
Save the returned disk before releasing the lock or sending the report. -/
def Disk.freeze (disk : Disk segment peer Value) (request : Segment) :
    Option (Disk segment peer Value × Report Value) :=
  if request = segment ∧ segment.valid ∧ peer ∈ segment.copies then
    some ({ disk.flush with fenced := true }, ⟨segment, peer, disk.flush.saved⟩)
  else none

variable [DecidableEq Value]

def Report.agrees (first second : Report Value) : Bool :=
  first.records.isPrefixOf second.records || second.records.isPrefixOf first.records

/-- Reject conflicting suffixes even when the shortest copy misses them. -/
def consistent (segment : Segment) (reports : List (Report Value)) : Bool :=
  segment.valid && decide (reports.map Report.sender).Nodup && reports.all fun report =>
    decide (report.segment = segment ∧ report.sender ∈ segment.copies) && reports.all report.agrees

/-- One intact copy suffices to propose a length. Require its entire
prefix on every disk that answered. An empty inbox gives no proposal. -/
def choose (segment : Segment) (reports : List (Report Value)) : Option (List Value) :=
  if consistent segment reports then
    let shortest := reports.find? fun first => reports.all fun second => first.records.isPrefixOf second.records
    shortest.map Report.records
  else none

end QuorumKit.SegmentedLog
