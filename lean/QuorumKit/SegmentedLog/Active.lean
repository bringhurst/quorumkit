/-!
# Have all three disks saved Steve?

A and B have seven records. C has six. Try a second ACK from A.
The writer can issue only six receipts. Record seven has
index six in this segment.

See Calder et al., Windows Azure Storage, §4.3, on append and seal.
Metadata names one writer for the life of the segment. The host
checks the sender and opens the disk for this segment and copy ID.
A blank replacement needs a fresh ID. A writer that loses its place
must roll to a new segment. No clock enters the decision.
-/

namespace QuorumKit.SegmentedLog

structure Segment where
  lineage : Nat
  number : Nat
  generation : Nat
  start : Nat
  writer : Nat
  copies : List Nat
  deriving DecidableEq, Repr

def Segment.valid (segment : Segment) : Bool :=
  decide (segment.writer ∈ segment.copies ∧ segment.copies.Nodup)

structure Frame (Value : Type) where
  segment : Segment
  index : Nat
  record : Value
  deriving DecidableEq, Repr

structure Ack where
  segment : Segment
  sender : Nat
  count : Nat
  deriving DecidableEq, Repr

/-- Each count names the first record still missing at that copy. -/
structure Writer (segment : Segment) (Value : Type) where
  issued : List Value := []
  counts : Nat → Nat := fun _ => 0

variable {Value : Type} {segment : Segment} {peer : Nat}

def Writer.append (writerState : Writer segment Value) (sender : Nat) (record : Value) :
    Option (Writer segment Value × Frame Value) :=
  if segment.valid ∧ sender = segment.writer then
    some ({ writerState with issued := writerState.issued ++ [record] }, ⟨segment, writerState.issued.length, record⟩)
  else none

/-- An ACK covers all earlier records on that disk. -/
def Writer.hear (writerState : Writer segment Value) (ack : Ack) : Writer segment Value :=
  if ack.segment = segment ∧ ack.sender ∈ segment.copies ∧ ack.count ≤ writerState.issued.length ∧
      writerState.counts ack.sender < ack.count then
    { writerState with counts := fun peer => if peer = ack.sender then ack.count else writerState.counts peer }
  else writerState

def Writer.committed (writerState : Writer segment Value) : Nat :=
  if segment.valid then (segment.copies.map writerState.counts).foldr min writerState.issued.length else 0

/-- A crash leaves the saved prefix and can lose the whole queue. -/
structure Disk (segment : Segment) (peer : Nat) (Value : Type) where
  saved : List Value := []
  pending : List Value := []
  fenced : Bool := false
  deriving DecidableEq, Repr

/-- The next frame follows all earlier frames, including those still in
memory. A duplicate or gap must leave the queue alone. -/
def Disk.stage (disk : Disk segment peer Value) (sender : Nat) (frame : Frame Value) :
    Option (Disk segment peer Value) :=
  if segment.valid ∧ peer ∈ segment.copies ∧ frame.segment = segment ∧ sender = segment.writer ∧
      disk.fenced = false ∧ frame.index = disk.saved.length + disk.pending.length then
    some { disk with pending := disk.pending ++ [frame.record] }
  else none

/-- Finish up to `count` queued records in order. The host must wait for
this prefix to reach durable storage before sending the cumulative ACK. -/
def Disk.flushBatch (disk : Disk segment peer Value) (count : Nat) : Disk segment peer Value :=
  { disk with saved := disk.saved ++ disk.pending.take count, pending := disk.pending.drop count }

/-- The seal drains every outstanding batch before reporting a length. -/
def Disk.flush (disk : Disk segment peer Value) : Disk segment peer Value :=
  { disk with saved := disk.saved ++ disk.pending, pending := [] }

/-- On a failed save, recover the last complete prefix before resuming. -/
def Disk.recover (disk : Disk segment peer Value) : Disk segment peer Value :=
  { disk with pending := [] }

def Disk.ack (disk : Disk segment peer Value) : Ack :=
  ⟨segment, peer, disk.saved.length⟩

end QuorumKit.SegmentedLog
