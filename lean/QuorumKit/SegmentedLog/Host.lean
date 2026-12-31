import QuorumKit.SegmentedLog.Publication

/-!
# Which callbacks can the partition lose in a crash?

This host applies one partition command at a time. A received packet can
vanish before the disk completion. After the write completes, a restart
must apply the command even if the application callback never ran.

The host pauses delivery during a snapshot. It can stop after any file
operation. Only the disk, the partition's log ID and the outcome of an
atomic rename cross a restart. The group resends any missing command.
-/

namespace QuorumKit.SegmentedLog.Host
open Snapshot

/-- `committed` counts partition slots, including metadata changes.
The log and its commit marker reach disk in the same durable operation. -/
structure Store where
  base : Image
  log : List Command
  committed : Nat
  deriving DecidableEq, Repr

inductive Phase where
  | idle
  | writing (command : Command)
  | awaitingApply (command : Command)
  | copying (target : Image) (install : Install)
  deriving DecidableEq, Repr

structure Replica where
  disk : Store
  state : State
  phase : Phase := .idle
  deriving DecidableEq, Repr

inductive Event where
  | deliver (command : Command)
  | saved
  | apply
  | snapshot
  | file (operation : Action)
  | publish
  | restart (switched : Bool)
  deriving DecidableEq, Repr

/-- Use the provisioned log ID on every reopen. A corrupt or incomplete
image stops startup. Never bootstrap an empty partition on this path. -/
def boot (origin : Nat) (disk : Store) : Option Replica := do
  let state ← reopen origin disk.committed disk.base disk.log
  return ⟨disk, state, .idle⟩

/-- Preserve the original committed slot when removing a covered prefix. -/
def Store.select (disk : Store) (target : Image) (install : Install) (switched : Bool) : Store :=
  let (base, log) := install.crash disk.base target disk.log switched
  { disk with base, log }

def Replica.step (origin : Nat) (replica : Replica) (event : Event) : Option Replica := do
  let disk := replica.disk
  match replica.phase, event with
  | .idle, .deliver cmd =>
    guard (cmd.slot = disk.committed + 1)
    return { replica with phase := .writing cmd }
  | .writing cmd, .saved =>
    let saved := { disk with log := disk.log ++ [cmd], committed := cmd.slot }
    return { replica with disk := saved, phase := .awaitingApply cmd }
  | .awaitingApply cmd, .apply =>
    let state ← replica.state.apply cmd
    return ⟨disk, state, .idle⟩
  | .idle, .snapshot =>
    let image ← capture replica.state
    return { replica with phase := .copying image {} }
  | .copying image install, .file op =>
    let next ← install.step image op
    return { replica with phase := .copying image next }
  | .copying image install, .publish =>
    let .durable _ := install.stage | none
    guard (!install.stopped)
    return ⟨disk.select image install true, replica.state, .idle⟩
  | .copying image install, .restart switched => boot origin (disk.select image install switched)
  | _, .restart _ => boot origin disk
  | _, _ => none

end QuorumKit.SegmentedLog.Host
