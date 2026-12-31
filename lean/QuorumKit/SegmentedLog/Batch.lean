import QuorumKit.Foundation.BigEndian
import QuorumKit.SegmentedLog.Requests

/-!
# Which bytes can a replica acknowledge?

The host writes a batch after the last complete frame. It syncs the data
before publishing a small commit marker. The marker names the disk, the
assignment, the byte boundary, the record count and the fence. Publishing
it requires atomic replacement and a successful directory sync. Only then
can the host acknowledge the new prefix or report a fence.

A crash can leave a partial frame after that boundary. The old index can
also point past the data. Rebuild it from the frames before serving reads.
A host must reject damage to the synced prefix. This model assumes a disk
that preserves synced bytes and allows short writes in the new tail.
-/

namespace QuorumKit.SegmentedLog.Batch
open Foundation.BigEndian (bytes decode)

abbrev Bytes := List UInt8
abbrev Record := AppendRecord Bytes

/-- A frame holds four unsigned 64-bit fields in network order and the
exact payload. A zero-length record still occupies a log position. -/
def fits (item : Record) : Bool :=
  decide (item.request < 256 ^ 8 ∧ item.position.lineage < 256 ^ 8 ∧
    item.position.offset < 256 ^ 8 ∧ item.value.length < 256 ^ 8)

def frame (item : Record) : Bytes :=
  bytes 8 item.request ++ bytes 8 item.position.lineage ++ bytes 8 item.position.offset ++
    bytes 8 item.value.length ++ item.value

def pack (items : List Record) : Option Bytes :=
  if items.all fits then some (items.flatMap frame) else none

/-- Return the rest to the next decoder. Never pad a short field. -/
def field (input : Bytes) (size : Nat) : Option (Bytes × Bytes) :=
  if size ≤ input.length then some (input.take size, input.drop size) else none

def word (input : Bytes) : Option (Nat × Bytes) := do
  let (raw, rest) ← field input 8
  return (decode raw, rest)

def unpack (input : Bytes) : Option (Record × Bytes) := do
  let (key, input) ← word input
  let (origin, input) ← word input
  let (offset, input) ← word input
  let (size, input) ← word input
  let (payload, rest) ← field input size
  return (⟨key, payload, ⟨origin, offset⟩⟩, rest)

/-- The marker fixes both the byte count and the number of records.
A leftover byte inside the published prefix means the counts disagree. -/
def scan : Nat → Bytes → Option (List Record)
  | 0, input => if input.isEmpty then some [] else none
  | count + 1, input => do
    let (item, rest) ← unpack input
    return item :: (← scan count rest)

/-- Byte starts relative to the first frame in this file. Reconstruct the
index even when an earlier attempt to sync the index failed part way. -/
def starts (pos : Nat) : List Record → List Nat
  | [] => []
  | item :: rest => pos :: starts (pos + (frame item).length) rest

structure Marker where
  segment : Segment
  peer : Nat
  count : Nat
  size : Nat
  fenced : Bool
  deriving DecidableEq, Repr

structure Files where
  marker : Marker
  data : Bytes
  index : List Nat
  deriving DecidableEq, Repr

variable {segment : Segment} {peer : Nat}

/-- A replica file starts at the segment offset. The request table in
an application snapshot starts at zero, even after expiration. -/
def ordered (start : Address) (items : List Record) : Bool :=
  decide (items.map AppendRecord.request).Nodup && items.zipIdx.all fun (item, index) =>
    item.position == ⟨start.lineage, start.offset + index⟩

/-- A marker identifies the file. Also check the log ID and absolute
position inside each frame. A request may appear only once on this disk.
The host still has to protect the saved bytes against damage or rollback. -/
def belongs (segment : Segment) (peer : Nat) (items : List Record) : Bool :=
  segment.valid && decide (peer ∈ segment.copies) && ordered ⟨segment.lineage, segment.start⟩ items

/-- Prepare the bytes and marker for a flush. Only saved frames belong
in this image. A later write can leave other bytes beyond `size`. -/
def prepare (disk : Disk segment peer Record) : Option Files := do
  guard (belongs segment peer disk.saved)
  let data ← pack disk.saved
  let marker := Marker.mk segment peer disk.saved.length data.length disk.fenced
  return ⟨marker, data, starts 0 disk.saved⟩

def recover (segment : Segment) (peer : Nat) (files : Files) :
    Option (Disk segment peer Record × List Nat) := do
  let cut := files.marker
  guard (cut.segment = segment ∧ cut.peer = peer ∧ cut.size ≤ files.data.length)
  let saved ← scan cut.count (files.data.take cut.size)
  guard (belongs segment peer saved)
  return (⟨saved, [], cut.fenced⟩, starts 0 saved)

end QuorumKit.SegmentedLog.Batch
