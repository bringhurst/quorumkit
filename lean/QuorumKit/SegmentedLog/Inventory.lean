import QuorumKit.SegmentedLog.Directory

/-!
# Can C throw away its extra record?

A and B sealed two records. C returns with three. Check the committed
seal and the first two records before trimming C. A store with just
one record needs a copy from a good disk. Silence tells us nothing.

See Calder et al., Windows Azure Storage, §4.3 on sealing and repair.
The directory orders changes to one sealed segment. The host checks
the copy ID and reads the current revision under the same lock as the
disk change. A blank disk gets a fresh ID, even at the same address.
-/

namespace QuorumKit.SegmentedLog

/-- The original segment identifies the write stream. Its sealed copies
can change independently of the original writer and replica set. -/
structure Archive (segment : Segment) (Value : Type) where
  records : List Value
  revision : Nat := 0
  copies : List Nat := segment.copies
  retired : List Nat := []
  deriving DecidableEq, Repr

structure Inventory (Value : Type) where
  segment : Segment
  revision : Nat
  copy : Nat
  saved : List Value
  deriving DecidableEq, Repr

inductive Condition where
  | unknown
  | short
  | ready
  | excess
  | conflict
  deriving DecidableEq, Repr

variable {segment : Segment} {Value : Type}

/-- Start the copy directory once, on commitment of the seal. -/
def Entry.archive (entry : Entry Value) (segment : Segment) : Option (Archive segment Value) :=
  match entry with
  | .sealed data _ => if segment.valid then some { records := data } else none
  | _ => none

namespace Archive

variable [DecidableEq Value]

/-- A reply must name the disk we asked about and the directory we read. -/
def inspect (archive : Archive segment Value) (peer : Nat) (reply : Option (Inventory Value)) : Condition :=
  match reply with
  | none => .unknown
  | some report =>
    if report.segment ≠ segment ∨ report.revision ≠ archive.revision ∨
        report.copy ≠ peer ∨ peer ∉ archive.copies then .unknown
    else if report.saved = archive.records then .ready
    else if report.saved.isPrefixOf archive.records then .short
    else if archive.records.isPrefixOf report.saved then .excess
    else .conflict

/-- Return a new disk image only for a strict extension of the seal. -/
def trim (archive : Archive segment Value) (peer : Nat) (localDisk : Inventory Value) : Option (List Value) :=
  if archive.inspect peer (some localDisk) = .excess then some (localDisk.saved.take archive.records.length)
  else none

/-- Read the bytes from a current copy. The receiver saves the complete
image before it sends a new inventory report. -/
def fetch (archive : Archive segment Value) (source : Inventory Value) : Option (List Value) :=
  if source.segment = segment ∧ source.revision = archive.revision ∧ source.copy ∈ archive.copies then
    (Entry.sealed archive.records none).readSeal source.saved
  else none

/-- Fill the missing suffix from an intact source. A conflict needs
inspection before the store can replace any existing bytes. -/
def repair (archive : Archive segment Value) (peer : Nat) (localDisk source : Inventory Value) : Option (List Value) :=
  if archive.inspect peer (some localDisk) = .short then
    (archive.fetch source).map fun bytes => localDisk.saved ++ bytes.drop localDisk.saved.length
  else none

/-- Add the spare only after verifying every record on it. -/
def publish (archive : Archive segment Value) (spare : Nat) (report : Inventory Value) :
    Option (Archive segment Value) :=
  if report = ⟨segment, archive.revision, spare, archive.records⟩ ∧
      spare ∉ archive.copies ∧ spare ∉ archive.retired then
    some { archive with revision := archive.revision + 1, copies := spare :: archive.copies }
  else none

/-- Confirm the original replication factor on distinct disks. The host
keeps these disks intact through the change. -/
def complete (archive : Archive segment Value) (keep : List Nat) (reports : List (Inventory Value)) : Bool :=
  decide (segment.valid ∧ segment.copies.length ≤ keep.length ∧ keep.Nodup ∧
    ∀ peer ∈ keep, Inventory.mk segment archive.revision peer archive.records ∈ reports)

/-- Record removal in the directory before asking the disk to delete. -/
def retire (archive : Archive segment Value) (peer : Nat) (reports : List (Inventory Value)) :
    Option (Archive segment Value) :=
  let keep := archive.copies.erase peer
  if peer ∈ archive.copies ∧ peer ∉ keep ∧ archive.complete keep reports then
    some { archive with revision := archive.revision + 1, copies := keep, retired := peer :: archive.retired }
  else none

/-- Check the target disk and revision again at deletion. A missing
inventory response cannot stand in for a retirement decision. -/
def canErase (archive : Archive segment Value) (peer : Nat) (target : Inventory Value)
    (reports : List (Inventory Value)) : Bool :=
  decide (target.segment = segment ∧ target.revision = archive.revision ∧ target.copy = peer ∧
    peer ∈ archive.retired ∧ peer ∉ archive.copies) && archive.complete archive.copies reports

end Archive
end QuorumKit.SegmentedLog
