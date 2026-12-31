import QuorumKit.Sharding.Transfer

/-!
# Can a restarted group use a grant from the old map?

A merge has two sources. The coordinator can crash after just one
source saves its stop. Keep that group's old assignment on disk, with
the stop beside it. A request goes to the local group even when the
caller has missed every map update.

Each event changes one durable record. The decision group binds a
transaction to the reserved edit and its participants before any stop.
Commit means recovery must finish the move. The directory publishes
the new map only after the sources stop and the copy passes verification.
See Gray and Lamport, Consensus on Transaction Commit, §3.1.
-/

namespace QuorumKit.Sharding

/-- Operation IDs never repeat in this directory. The row identifies
one assignment, including its endpoints, group and assignment epoch. -/
structure Fence (size : Nat) where
  operation : Nat
  row : Row size
  deriving DecidableEq, Repr

/-- The directory, transaction service and partition groups recover from
separate logs. `installed` includes obsolete grants. The host reads each
group's latest committed term and stops before it resumes service. -/
structure Handoff (size : Nat) where
  directory : Directory size
  decisions : List Decision := []
  installed : List (Row size)
  fences : List (Fence size) := []

namespace Handoff
variable {size : Nat}

inductive Event (size : Nat) where
  | reserve (edit : Edit size)
  | decide (edit : Edit size) (decision : Decision)
  | stop (operation : Nat) (row : Row size)
  | update (operation : Nat) (command : Command)
  | start (operation : Nat) (row : Row size)
  | restart
  deriving DecidableEq, Repr

def initial (table : RangeMap size) : Handoff size :=
  { directory := { table }, installed := table.rows }

def retired (s : Handoff size) (row : Row size) : Bool :=
  s.fences.any (·.row == row)

/-- Every installed row can get a packet. Only the receiving group's
own records and term determine the answer. No map lookup runs here. -/
def gates (s : Handoff size) (terms : Nat → Nat) : List (Gate size) :=
  s.installed.map fun row => { row, term := terms row.group, retired := s.retired row }

def decision (task : Task size) (commit : Bool) : Decision :=
  ⟨task.edit.operation, task.groups, commit⟩

/-- A report from the other half of a merge cannot stand in for this
row. Check the operation too, even for two moves of the same extent. -/
def stopped (s : Handoff size) (operation : Nat) (task : Task size) : Bool :=
  task.edit.sources.all fun row => s.fences.contains ⟨operation, row⟩

def permitted (s : Handoff size) (operation : Nat) (task : Task size) : Command → Bool
  | .abort => s.decisions.contains (decision task false)
  | .freeze => s.stopped operation task
  | .publish result => s.stopped operation task && s.decisions.contains result
  | _ => true

/-- The coordinator has no durable state of its own. After a lost reply
it rereads the task, decision and local records. A rejected event writes
nothing. The host authenticates the transaction and the image bytes. -/
def step (s : Handoff size) (event : Event size) : Option (Handoff size) := do
  match event with
  | .reserve edit => return { s with directory := ← s.directory.reserve edit }
  | .decide edit result =>
    let task ← s.directory.lookup result.operation
    guard (task.edit = edit ∧ task.stage = .intent ∧ result = decision task result.commit)
    guard (!s.decisions.any (·.operation == result.operation))
    return { s with decisions := result :: s.decisions }
  | .stop operation row =>
    let task ← s.directory.lookup operation
    guard (task.stage = .intent ∧ row ∈ task.edit.sources ∧ decision task true ∈ s.decisions)
    guard (row ∈ s.installed ∧ !s.retired row)
    return { s with fences := ⟨operation, row⟩ :: s.fences }
  | .update operation command =>
    let task ← s.directory.lookup operation
    guard (s.permitted operation task command)
    let next ← s.directory.apply operation command
    return { s with directory := next }
  | .start operation row =>
    let task ← s.directory.lookup operation
    let active : Bool := match task.stage with | .serving _ => true | _ => false
    guard active

    -- A remote edit can advance the map revision before this group
    -- opens. Check the full assignment in the latest map.
    guard (row ∈ task.edit.targets ∧ row ∈ s.directory.table.rows ∧ row ∉ s.installed)
    return { s with installed := row :: s.installed }
  | .restart => return s

/-- A new coordinator can issue the next command or request missing
information. Read the sealed bytes and the destination separately. -/
inductive Work (size : Nat) where
  | decide (edit : Edit size) (groups : List Nat)
  | seal
  | verify
  | send (event : Event size)
  | done
  deriving DecidableEq, Repr

/-- Read the durable records at each group. A concurrent save can make
this answer stale. `step` checks the command again at its destination. -/
def resume (s : Handoff size) (operation : Nat) : Option (Work size) := do
  let task ← s.directory.lookup operation
  match task.stage with
  | .intent =>
    if s.decisions.contains (decision task false) then return .send (.update operation .abort)
    if !s.decisions.contains (decision task true) then return .decide task.edit task.groups

    let missing := task.edit.sources.find? fun row => !s.fences.contains ⟨operation, row⟩
    match missing with
    | some row => return .send (.stop operation row)
    | none => return .send (.update operation .freeze)
  | .frozen => return .seal
  | .sealed _ => return .verify
  | .verified _ => return .send (.update operation (.publish (decision task true)))
  | .published _ => return .send (.update operation .activate)
  | .serving _ =>
    match task.edit.targets.find? (fun row => !s.installed.contains row) with
    | some row => return .send (.start operation row)
    | none => return .done
  | .aborted => return .done

end Handoff
end QuorumKit.Sharding
