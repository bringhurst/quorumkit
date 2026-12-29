import QuorumKit.SegmentedLog.Seal

/-!
# Where does the next segment start?

The segment starts at 24 and closes with seven records. The coordinator
crashes before opening the next one. On restart it reads the decision
and puts the next record at 31. Try sending the seal request again with
a different set of replies.

See Calder et al., Windows Azure Storage, §4.1, on the stream manager.
One metadata group orders all changes for this segment. Each step here
is one committed entry. A new coordinator reads the committed state
before issuing more work. Only a committed close can authorize a fence.
-/

namespace QuorumKit.SegmentedLog

/-- One directory entry per segment. The records in a seal stand for
its length and evidence of the contents. Reads still need a disk. -/
inductive Entry (Value : Type) where
  | active
  | closing
  | sealed (records : List Value) (successor : Option Segment)
  deriving DecidableEq, Repr

inductive Change (Value : Type) where
  | stop
  | publish (reports : List (Report Value))
  | roll (writer : Nat) (copies : List Nat)
  deriving DecidableEq, Repr

variable {Value : Type}

def Segment.successor (segment : Segment) (count writer : Nat) (copies : List Nat) : Segment :=
  { segment with number := segment.number + 1, start := segment.start + count, writer, copies }

/-- Reject a command sent to the wrong entry. A retry reads the entry
again to learn the result of any earlier call. -/
def Entry.apply [DecidableEq Value] (entry : Entry Value) (segment expected : Segment) (change : Change Value) :
    Entry Value :=
  if segment = expected ∧ segment.valid then
    match entry, change with
    | .active, .stop => .closing
    | .closing, .publish reports =>
      match choose segment reports with
      | some data => .sealed data none
      | none => entry
    | .sealed data none, .roll writer copies =>
      let next := segment.successor data.length writer copies
      if next.valid then .sealed data (some next) else entry
    | _, _ => entry
  else entry

variable {segment : Segment} {peer : Nat}

/-- The local tail can include uncommitted records or miss a recent charge. -/
def Disk.localTail (disk : Disk segment peer Value) : List Value := disk.saved

/-- Use one read barrier for the current entry and the writer's committed
count. Serve exactly that prefix after the local disk has caught up. -/
def Disk.freshTail (disk : Disk segment peer Value) (current : Segment) (entry : Entry Value)
    (writer : Writer segment Value) : Option (List Value) :=
  match entry with
  | .active =>
    if current = segment ∧ segment.valid ∧ peer ∈ segment.copies ∧ disk.fenced = false ∧
        writer.committed ≤ disk.saved.length then some (disk.saved.take writer.committed)
    else none
  | _ => none

/-- A verified copy may have extra bytes. Never return them to a reader. -/
def Entry.readSeal [DecidableEq Value] (entry : Entry Value) (copy : List Value) : Option (List Value) :=
  match entry with
  | .sealed data _ => if data.isPrefixOf copy then some (copy.take data.length) else none
  | _ => none

end QuorumKit.SegmentedLog
