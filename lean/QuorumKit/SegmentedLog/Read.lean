import QuorumKit.SegmentedLog.Directory

/-!
# Can a reader skip a record at a segment boundary?

Start at the first live segment in a committed metadata view. Follow
each successor in that view. A sealed segment contributes its final
prefix. The last segment can still be active. The host authenticates
the copies and the writer's commit count for the same assignment.
-/

namespace QuorumKit.SegmentedLog

/-- One verified prefix. The next segment comes from the published seal.
Only the last page can end without a successor. -/
structure Page (Value : Type) where
  segment : Segment
  records : List Value
  next : Option Segment
  deriving DecidableEq, Repr

variable {Value : Type} {segment : Segment} {peer : Nat}

/-- Ignore any local tail beyond the committed length. -/
def Page.sealed [DecidableEq Value] (segment : Segment) (entry : Entry Value) (copy : List Value) :
    Option (Page Value) :=
  match entry with
  | .sealed _ next => (entry.readSeal copy).map fun records => ⟨segment, records, next⟩
  | _ => none

/-- Read the current assignment and writer state at one read barrier.
The serving replica must have caught up through the commit count. -/
def Page.fresh (current : Segment) (entry : Entry Value) (writer : Writer segment Value)
    (disk : Disk segment peer Value) : Option (Page Value) :=
  (disk.freshTail current entry writer).map fun records => ⟨segment, records, none⟩

/-- A follower may know an older commit count. A count in a message is
valid only for that segment. Return at most the local durable prefix. -/
def Page.follower (source : Segment) (entry : Entry Value) (count : Nat) (disk : Disk segment peer Value) :
    Option (Page Value) :=
  match entry with
  | .active =>
    if source = segment ∧ segment.valid ∧ peer ∈ segment.copies ∧ disk.fenced = false then
      some ⟨segment, disk.saved.take count, none⟩
    else none
  | _ => none

/-- Check the link even across empty segments. Matching offsets alone
cannot detect a missing empty segment or a different log at that offset. -/
def Page.collect (expected : Segment) : List (Page Value) → Option (List Value)
  | [] => none
  | page :: rest =>
    if page.segment = expected then
      match page.next with
      | none => if rest.isEmpty then some page.records else none
      | some next =>
        if next.lineage = expected.lineage ∧ next.number = expected.number + 1 ∧
            next.start = expected.start + page.records.length then
          (collect next rest).map (page.records ++ ·)
        else none
    else none

inductive Read (Value : Type) where
  | records (values : List Value)
  | expired (start : Nat)
  | retry
  deriving DecidableEq, Repr

/-- The host gets `first` from the current metadata group. A missing
page or a mixed view needs a retry. An expired offset needs a new cursor. -/
def read (first : Segment) (pages : List (Page Value)) (offset count : Nat) : Read Value :=
  if offset < first.start then .expired first.start
  else match Page.collect first pages with
    | none => .retry
    | some records =>
      if offset ≤ first.start + records.length then .records ((records.drop (offset - first.start)).take count)
      else .retry

end QuorumKit.SegmentedLog
