import QuorumKit.SegmentedLog.Batch
import QuorumKit.SegmentedLog.Journal

/-!
# Which command should the partition group replay first?

`applied` is the last partition log index in the snapshot. It counts
metadata operations too. Zero means no commands have applied. The next
index is `applied + 1`. A producer's position counts data records alone.

The group authenticates each decision and gives recovery its committed
index. Startup needs the snapshot and the committed entries through that
index. The host must keep the snapshot manifest and payload together and
check their integrity before asking the group to serve requests.
-/

namespace QuorumKit.SegmentedLog.Snapshot
open Batch (Bytes Record)

structure State where
  applied : Nat
  book : Journal Bytes
  fenced : Bool
  deriving DecidableEq, Repr

/-- The partition saves a stop separately from the metadata group's roll.
Only a link from the stopped segment authorizes the next writer. -/
inductive Change where
  | append (source : Segment) (index : Nat) (item : Record)
  | stop (source : Segment)
  | roll (source : Segment) (decision : Entry Record)
  | expire (source : Segment) (decision : Entry Record)
  deriving DecidableEq, Repr

structure Command where
  slot : Nat
  change : Change
  deriving DecidableEq, Repr

/-- Replay only decisions committed by this partition. In particular an
append here has already passed the writer's cumulative ACK check. -/
def State.apply (s : State) (cmd : Command) : Option State := do
  guard (cmd.slot = s.applied + 1)
  match cmd.change with
  | .append segment index item =>
    guard (!s.fenced)
    let book ← s.book.applyFrame segment index item
    return ⟨cmd.slot, book, false⟩
  | .stop segment =>
    guard (segment = s.book.active)
    return ⟨cmd.slot, s.book, true⟩
  | .roll segment decision =>
    guard s.fenced
    let book ← s.book.roll segment decision
    return ⟨cmd.slot, book, false⟩
  | .expire segment decision =>
    let book ← s.book.expire segment decision
    return ⟨cmd.slot, book, s.fenced⟩

structure Manifest where
  applied : Nat
  first : Segment
  active : Segment
  fenced : Bool
  count : Nat
  size : Nat
  deriving DecidableEq, Repr

structure Image where
  manifest : Manifest
  data : Bytes
  deriving DecidableEq, Repr

/-- The directory can drop a prefix of segments. It cannot change an
old request ID or renumber a record. When only one segment remains,
both ends must name the same assignment, including its copies. -/
def valid (book : Journal Bytes) : Bool :=
  let first := book.first
  let active := book.active
  first.valid && active.valid &&
    decide (first.lineage = active.lineage ∧ first.generation = active.generation ∧
      first.number ≤ active.number ∧ (first.number = active.number → first = active) ∧
      first.start ≤ active.start ∧ active.start ≤ book.results.length) &&
    Batch.ordered ⟨first.lineage, 0⟩ book.results.reverse

/-- Include expired results. The retry window covers the life of the log.
The payload saves newest first, just like the in-memory lookup list. -/
def capture (s : State) : Option Image := do
  guard (valid s.book)
  let data ← Batch.pack s.book.results
  let manifest := Manifest.mk s.applied s.book.first s.book.active s.fenced s.book.results.length data.length
  return ⟨manifest, data⟩

def restore (image : Image) : Option State := do
  let m := image.manifest
  guard (image.data.length = m.size)
  let results ← Batch.scan m.count image.data
  let book := Journal.mk m.first m.active results
  guard (valid book)
  return ⟨m.applied, book, m.fenced⟩

/-- Before prefix truncation the old commands may still be present. Skip
those slots once. Reject any subsequent gap, duplicate or uncommitted tail.
The host may keep an uncommitted tail separately for reconciliation. -/
def reopen (origin committed : Nat) (image : Image) (entries : List Command) : Option State := do
  let s ← restore image
  guard (s.book.first.lineage = origin)
  let pending := entries.dropWhile fun cmd => cmd.slot ≤ s.applied
  let final ← pending.foldlM State.apply s
  guard (final.applied = committed)
  return final

end QuorumKit.SegmentedLog.Snapshot
