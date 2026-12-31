import QuorumKit.SegmentedLog.Snapshot

/-!
# When can the archive discard a partition command?

Write the payload under a fresh name. Sync the file and its directory
entry before writing a temporary manifest that names it. Replace the old
manifest atomically. Keep both payloads and the old log until the second
directory sync succeeds. At that point the new manifest survives a crash.

One installation uses one immutable image. A successful write stores the
next bytes of that image. A failed call stops the installer. A failed
rename or directory sync can leave either manifest on disk. Recovery must
work in both cases. The host authenticates the files and rejects a missing
or damaged file, even if an older snapshot is still present.
-/

namespace QuorumKit.SegmentedLog.Snapshot

/-- `written` counts payload bytes. `through` is the last partition slot
removed, including the command in that slot. Zero removes no commands. -/
inductive Stage where
  | writing (written : Nat)
  | dataSynced
  | named
  | manifest
  | ready
  | renamed
  | durable (through : Nat)
  deriving DecidableEq, Repr

inductive Action where
  | write (count : Nat)
  | syncData
  | syncDirectory
  | writeManifest
  | syncManifest
  | rename
  | truncate (through : Nat)
  | fail
  deriving DecidableEq, Repr

structure Install where
  stage : Stage := .writing 0
  stopped : Bool := false
  deriving DecidableEq, Repr

/-- The manifest write completes as one action. A short manifest write
ends the attempt with `fail`. Its temporary name never enters recovery. -/
def Stage.advance (target : Image) : Stage → Action → Option Stage
  | .writing n, .write count => do
    guard (0 < count ∧ n + count ≤ target.data.length)
    return .writing (n + count)
  | .writing n, .syncData => do
    guard (n = target.data.length)
    return .dataSynced
  | .dataSynced, .syncDirectory => some .named
  | .named, .writeManifest => some .manifest
  | .manifest, .syncManifest => some .ready
  | .ready, .rename => some .renamed
  | .renamed, .syncDirectory => some (.durable 0)
  | .durable n, .truncate through => do
    guard (n ≤ through ∧ through ≤ target.manifest.applied)
    return .durable through
  | _, _ => none

/-- An error on an atomic rename may arrive after the name changed.
Treat that failure as a crash in the window before the directory sync. -/
def Install.step (target : Image) (s : Install) (action : Action) : Option Install := do
  guard (!s.stopped)
  if action = .fail then
    let stage := if s.stage = .ready then Stage.renamed else s.stage
    return ⟨stage, true⟩

  let stage ← s.stage.advance target action
  return ⟨stage, false⟩

/-- `switched` selects the outcome of an unsynced rename. Before rename
only the old manifest is visible. After sync only the new one is visible. -/
def Install.crash (s : Install) (old target : Image) (log : List Command) (switched : Bool) :
    Image × List Command :=
  match s.stage with
  | .renamed => (if switched then target else old, log)
  | .durable through => (target, log.dropWhile fun cmd => cmd.slot ≤ through)
  | _ => (old, log)

def Install.restart (s : Install) (origin committed : Nat) (old target : Image)
    (log : List Command) (switched : Bool) : Option State :=
  let (image, entries) := s.crash old target log switched
  reopen origin committed image entries

end QuorumKit.SegmentedLog.Snapshot
