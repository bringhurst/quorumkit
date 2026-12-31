import QuorumKit.SegmentedLog.Inventory

/-!
# Who still needs the oldest copy?

A consumer can hold a file open when the log start moves. A repair can
still be copying from it. The host serializes opens, closes and deletion
under the same disk lock. It reads the committed log start and copy
directory again inside that lock. A replacement disk has a fresh copy ID.
-/

namespace QuorumKit.SegmentedLog.Retention

/-- A delete names the original assignment, copy and directory revision.
A network address alone can name a different disk after a restart. -/
structure Target where
  segment : Segment
  copy : Nat
  revision : Nat
  deriving DecidableEq, Repr

inductive Use where
  | consumer
  | repair
  deriving DecidableEq, Repr

/-- Each open gets a serial number local to this copy and process
incarnation. A close from a previous process cannot release a new pin. -/
structure Pin where
  segment : Segment
  copy : Nat
  incarnation : Nat
  serial : Nat
  purpose : Use
  deriving DecidableEq, Repr

structure File (Value : Type) where
  image : Inventory Value
  incarnation : Nat
  next : Nat := 0
  pins : List Pin := []
  deriving DecidableEq, Repr

variable {Value : Type} {segment : Segment}

/-- A roll keeps the generation. If the log starts on this very segment,
the directory must also name the same writer and copies. A new generation
can reuse the number and offset while all the old files still exist. -/
def sameLog (first segment : Segment) : Bool :=
  first.valid && segment.valid && decide (first.lineage = segment.lineage ∧
    first.generation = segment.generation ∧ (first.number = segment.number → first = segment))

/-- A reader or repair can only open a segment at or after the start. -/
def available (first segment : Segment) : Bool :=
  sameLog first segment && decide (first.number ≤ segment.number ∧ first.start ≤ segment.start)

namespace File

def matchesTarget (file : File Value) (target : Target) (archive : Archive segment Value) : Bool :=
  decide (target.segment = segment ∧ target.copy = file.image.copy ∧ target.revision = archive.revision ∧
    file.image.segment = segment ∧ file.image.revision = archive.revision)

/-- Both an ordinary read and a repair need a current, verified source.
An open after expiration must refresh its cursor. -/
def pin [DecidableEq Value] (file : File Value) (first : Segment) (archive : Archive segment Value)
    (purpose : Use) : Option (File Value × Pin) := do
  guard (available first segment)
  guard ((archive.fetch file.image).isSome)

  let token := Pin.mk segment file.image.copy file.incarnation file.next purpose
  return ({ file with pins := token :: file.pins, next := file.next + 1 }, token)

def release (file : File Value) (pin : Pin) : File Value :=
  { file with pins := file.pins.erase pin }

/-- Reopen the same disk after the old process and all its file handles
are gone. The host must advance the incarnation without reuse. The first
open in the new process can now use serial number zero again. -/
def restart (file : File Value) : File Value :=
  { file with incarnation := file.incarnation + 1, next := 0, pins := [] }

/-- A live segment needs evidence that the remaining copies cover the
replication policy. An expired segment needs the committed start beyond
its complete seal. Check the segment number too, since a seal can be empty. -/
def canErase [DecidableEq Value] (file : File Value) (target : Target) (first : Segment) (archive : Archive segment Value)
    (reports : List (Inventory Value)) : Bool :=
  file.matchesTarget target archive && file.pins.isEmpty && sameLog first segment &&
    if segment.number < first.number then decide (segment.start + archive.records.length ≤ first.start)
    else archive.canErase target.copy file.image reports

end File
end QuorumKit.SegmentedLog.Retention
