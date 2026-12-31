import QuorumKit.SegmentedLog.Host

/-!
# Can a late disk callback finish a new write?

One worker runs a partition. It sends a command to storage and schedules
application only after the disk completes. Application reads the last
saved command. During a checkpoint the worker gives each file operation
its own ticket. Old completions can still arrive after a restart.
-/

namespace QuorumKit.SegmentedLog.Callbacks
open Snapshot

/-- Each open gets a fresh incarnation. Start the sequence at zero on
open and advance it for every new job, including the next file write. -/
structure Ticket where
  incarnation : Nat
  sequence : Nat
  deriving DecidableEq, Repr

inductive Job where
  | idle
  | save (command : Command)
  | apply
  | checkpoint (image : Image) (install : Install)
  deriving DecidableEq, Repr

structure Worker where
  disk : Host.Store
  state : State
  ticket : Ticket
  job : Job := .idle
  deriving DecidableEq, Repr

inductive Completion where
  | synced
  | apply
  | file (operation : Action)
  | publish
  deriving DecidableEq, Repr

inductive Input where
  | packet (command : Command)
  | snapshot
  | callback (ticket : Ticket) (result : Completion)
  | restart (switched : Bool)
  deriving DecidableEq, Repr

namespace Worker

private def schedule (w : Worker) (job : Job) : Worker :=
  { w with job, ticket.sequence := w.ticket.sequence + 1 }

/-- One completion consumes one ticket. The application queue holds no
copy of the command. The disk owns those bytes until application ends. -/
def finish (w : Worker) (result : Completion) : Option Worker := do
  match w.job, result with
  | .save cmd, .synced =>
    let disk := { w.disk with committed := cmd.slot, log := w.disk.log ++ [cmd] }
    return { w.schedule .apply with disk }
  | .apply, .apply =>
    let cmd ← w.disk.log.getLast?
    let state ← w.state.apply cmd
    return { w.schedule .idle with state }
  | .checkpoint image install, .file action =>
    let next ← install.step image action
    return w.schedule (.checkpoint image next)
  | .checkpoint image install, .publish =>
    let .durable _ := install.stage | none
    guard (!install.stopped)
    return { w.schedule .idle with disk := w.disk.select image install true }
  | _, _ => none

/-- During a rename the filesystem may return either manifest. After a
restart no old I/O may still modify disk. Notifications can arrive late. -/
def recover (origin : Nat) (w : Worker) (switched : Bool) : Option Worker := do
  let disk := match w.job with
    | .checkpoint image install => w.disk.select image install switched
    | _ => w.disk
  let state ← reopen origin disk.committed disk.base disk.log
  return ⟨disk, state, ⟨w.ticket.incarnation + 1, 0⟩, .idle⟩

/-- Reject work out of order. Ignore a late notification before looking
at its result. A previous worker may have used the same sequence number. -/
def step (origin : Nat) (w : Worker) (input : Input) : Option Worker := do
  match input with
  | .packet cmd =>
    guard (w.job = .idle ∧ cmd.slot = w.disk.committed + 1)
    return w.schedule (.save cmd)
  | .snapshot =>
    guard (w.job = .idle)
    let image ← capture w.state
    return w.schedule (.checkpoint image {})
  | .callback ticket result =>
    if ticket = w.ticket then w.finish result else some w
  | .restart switched => w.recover origin switched

end Worker
end QuorumKit.SegmentedLog.Callbacks
