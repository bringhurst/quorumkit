import QuorumKit.SegmentedLog.Host
import QuorumKit.SegmentedLog.Retention

/-!
# Which sealed files can the archive unlink?

Read the log start from the partition at a barrier. The partition must
have applied its last durable command. Read the directory and inspect the
disks under the same lock as the change. A missing disk gives no report.
The host keeps every inspected copy intact until the change completes.
-/

namespace QuorumKit.SegmentedLog.Retention
open Batch (Record)

/-- One sealed segment. A copy ID names one disk for the life of the log.
The directory includes the seal. Only `files` holds the readable copies. -/
structure Copies (segment : Segment) where
  directory : Archive segment Record
  files : Nat → Option (File Record)

namespace Copies
variable {segment : Segment}

/-- Stamp a fresh observation with the revision read under the lock.
A replacement at the same address must answer under its own copy ID. -/
def inspect (s : Copies segment) (peer : Nat) : Option (File Record) := do
  let file ← s.files peer
  guard (file.image.copy = peer ∧ file.image.segment = segment)
  return { file with image.revision := s.directory.revision }

def reports (s : Copies segment) : List (Inventory Record) :=
  s.directory.copies.filterMap fun peer => (s.inspect peer).map File.image

def put (s : Copies segment) (peer : Nat) (value : Option (File Record)) : Copies segment :=
  { s with files := fun id => if id = peer then value else s.files id }

/-- The partition may still be applying the roll. A directory for a
future segment does not install its writer. Check the active end even
when an expired file no longer needs a live source. -/
def installed (segment : Segment) (r : Host.Replica) : Bool :=
  r.phase == .idle && available segment r.state.book.active

/-- A caller can cache a copy ID. It cannot choose the log start. -/
def pin (s : Copies segment) (r : Host.Replica) (peer : Nat) (purpose : Use) : Option (Copies segment × Pin) := do
  guard (installed segment r)
  let file ← s.inspect peer
  let (held, token) ← file.pin r.state.book.first s.directory purpose
  return (s.put peer (some held), token)

def release (s : Copies segment) (token : Pin) : Option (Copies segment) := do
  let file ← s.inspect token.copy
  return s.put token.copy (some (file.release token))

/-- A crash closes the process's handles. Start a new serial number
space so delayed closes and copy completions cannot use the old pins. -/
def restart (s : Copies segment) (peer : Nat) : Option (Copies segment) := do
  let file ← s.inspect peer
  return s.put peer (some ⟨file.image, file.incarnation + 1, 0, []⟩)

def current (s : Copies segment) (r : Host.Replica) (spare : Target) : Bool :=
  installed segment r && available r.state.book.first segment &&
    spare.segment == segment && spare.revision == s.directory.revision

/-- Finish the spare's sync. A failed write gives no completion. The
spare stays outside the directory until the group checks it again. -/
def saved (s : Copies segment) (r : Host.Replica) (token : Pin) (spare : Target) : Option (Copies segment) := do
  guard (s.current r spare)
  guard (spare.copy ∉ s.directory.copies ∧ spare.copy ∉ s.directory.retired ∧ (s.files spare.copy).isNone)

  let source ← s.inspect token.copy
  guard (token.purpose = .repair ∧ token ∈ source.pins)
  let bytes ← s.directory.fetch source.image
  let copy := Inventory.mk segment spare.revision spare.copy bytes
  return s.put spare.copy (some { image := copy, incarnation := 0 })

/-- Publication and retirement each take a separate directory slot.
A late repair cannot put an expired segment back into service. -/
def publish (s : Copies segment) (r : Host.Replica) (spare : Target) : Option (Copies segment) := do
  guard (s.current r spare)

  let file ← s.inspect spare.copy
  let directory ← s.directory.publish spare.copy file.image
  return { s with directory }

def retire (s : Copies segment) (target : Target) : Option (Copies segment) := do
  guard (target.segment = segment ∧ target.revision = s.directory.revision)
  let directory ← s.directory.retire target.copy s.reports
  return { s with directory }

/-- Recheck the target, pins, log start and all remaining files when
unlinking. Reports used at retirement may already be out of date. -/
def erase (s : Copies segment) (r : Host.Replica) (target : Target) : Option (Copies segment) := do
  guard (installed segment r)
  let file ← s.inspect target.copy
  guard (file.canErase target r.state.book.first s.directory s.reports)
  return s.put target.copy none

end Copies
end QuorumKit.SegmentedLog.Retention
