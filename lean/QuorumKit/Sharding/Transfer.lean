import QuorumKit.Sharding.Routing

/-!
# May the neighbor change its mind during a split?

A split of [12,4) and a merge starting at 4 both need the group at 4.
Reserve the groups on both sides of the edit. A second operation on a
remote part of the ring can still reserve its own groups.

See Glendenning et al., Scalable Consistency in Scatter, §4. Each call
here is one durable directory update. The host reads the current view
at a quorum and compares it again on admission. The directory can hold
application ranges or metadata shards. Each has its own version space.
-/

namespace QuorumKit.Sharding

structure Edit (size : Nat) where
  operation : Nat
  version : Nat
  sources : List (Row size)
  targets : List (Row size)
  deriving DecidableEq, Repr

variable {size : Nat}

namespace Edit

/-- A transfer can keep the original extent, halve it or undo a split.
Application merges also need the sibling check in `Range.merge`. -/
def shape (edit : Edit size) : Bool :=
  match edit.sources, edit.targets with
  | [parent], [left, right] => parent.arc.halve == some (left.arc, right.arc)
  | [left, right], [parent] => parent.arc.halve == some (left.arc, right.arc)
  | [prior], [next] => prior.arc == next.arc
  | _, _ => false

def current (edit : Edit size) (table : RangeMap size) : Bool :=
  edit.shape && edit.sources.all fun prior =>
    table.rows.contains prior && edit.targets.all fun next => prior.generation < next.generation

/-- Reserve both neighbors. The order of group IDs comes from the
committed map, followed by groups new to this operation. -/
def participants (edit : Edit size) (table : RangeMap size) : List Nat :=
  let needed := table.rows.filter fun row => edit.sources.any fun prior =>
    row == prior || prior.arc.adjacent row.arc || row.arc.adjacent prior.arc
  ((needed ++ edit.targets).map Row.group).eraseDups

/-- Read the current map again. A disjoint change may have committed
since reservation. Keep its rows when installing this edit. -/
def install (edit : Edit size) (table : RangeMap size) : Option (RangeMap size) := do
  guard (edit.current table)
  let rest := table.rows.filter fun row => !edit.sources.contains row
  let rows := (rest ++ edit.targets).mergeSort fun left right => left.arc.start ≤ right.arc.start
  RangeMap.check rows

end Edit

/-- The transaction service binds this ID permanently to the reserved
edit. Only its durable commit can authorize publication. -/
structure Decision where
  operation : Nat
  groups : List Nat
  commit : Bool
  deriving DecidableEq, Repr

inductive Stage where
  | intent
  | frozen
  | sealed (image : List UInt8)
  | verified (image : List UInt8)
  | published (revision : Nat)
  | serving (revision : Nat)
  | aborted
  deriving DecidableEq, Repr

inductive Command where
  | freeze
  | seal (image : List UInt8)
  | verify (received : List UInt8)
  | publish (decision : Decision)
  | activate
  | abort
  deriving DecidableEq, Repr

structure Task (size : Nat) where
  edit : Edit size
  groups : List Nat
  stage : Stage := .intent
  deriving DecidableEq, Repr

def Task.holds (task : Task size) : Bool :=
  match task.stage with
  | .aborted | .serving _ => false
  | _ => true

def Task.pauses (task : Task size) (row : Row size) : Bool :=
  match task.stage with
  | .intent | .aborted | .serving _ => false
  | .published _ => task.edit.targets.contains row
  | _ => task.edit.sources.contains row

/-- Freeze only after saving every source's retirement. From that point
recovery finishes forward. The image includes final offsets, data and
request results. Verify the complete copy before asking for a decision. -/
def Task.advance (task : Task size) (revision : Nat) (command : Command) : Option Stage :=
  match task.stage, command with
  | .intent, .abort => some .aborted
  | .intent, .freeze => some .frozen
  | .frozen, .seal image => some (.sealed image)
  | .sealed image, .verify received =>
    if image = received then some (.verified image) else none
  | .verified _, .publish decision =>
    if decision = ⟨task.edit.operation, task.groups, true⟩ then some (.published revision) else none
  | .published saved, .activate => some (.serving saved)
  | _, _ => none

structure Directory (size : Nat) where
  table : RangeMap size
  version : Nat := 0
  tasks : List (Task size) := []

namespace Directory

/-- Keep completed IDs to reject delayed commands. -/
def reserve (book : Directory size) (edit : Edit size) : Option (Directory size) := do
  let groups := edit.participants book.table
  guard (edit.version == book.version && edit.current book.table)
  guard (book.tasks.all fun task => task.edit.operation != edit.operation &&
    (!task.holds || groups.all fun group => !task.groups.contains group))

  let intent := Task.mk edit groups .intent
  return { book with tasks := intent :: book.tasks }

def lookup (book : Directory size) (operation : Nat) :=
  book.tasks.find? (fun task => task.edit.operation == operation)

/-- Reopen the journal and retry the next missing command. Install a
map and its publication marker in the same committed entry. -/
def apply (book : Directory size) (operation : Nat) (command : Command) : Option (Directory size) := do
  let task ← book.lookup operation
  let stage ← task.advance (book.version + 1) command
  let tasks := { task with stage } :: book.tasks.erase task

  match stage with
  | .published revision =>
    let table ← task.edit.install book.table
    return { table, version := revision, tasks }
  | _ => return { book with tasks }

/-- Open only committed rows without a pending stop. A paused key may
have no writer. A group can still serve its other ranges. -/
def gates (book : Directory size) (term : Nat → Nat) : List (Gate size) :=
  book.table.rows.map fun row =>
    { row, term := term row.group, retired := book.tasks.any (·.pauses row) }

/-- This permits dropping the old assignment. Deleting a physical copy
also needs the archive's current retirement and good-copy evidence. -/
def mayDrop (book : Directory size) (operation : Nat) (row : Row size) : Bool :=
  match book.lookup operation with
  | none => false
  | some task => task.stage == .serving book.version &&
    task.edit.sources.contains row && !book.table.rows.contains row

end Directory
end QuorumKit.Sharding
