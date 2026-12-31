import QuorumKit.SegmentedLog.Replication

/-!
# Can the archive computer take over file 1042?

The archive has two records. The second never committed. Compare its
answer with the one from the south office after Alice loses her reply.
-/

open QuorumKit.SegmentedLog.Replication

private def run (s : State String) (policy : Policy) (actions : List (Action String)) :=
  actions.foldlM (fun state action => state.step policy state.metadata.epoch action) s

private inductive Election where
  | south | stale | repair

private def readings (policy : Policy) (election : Election) : Option (List String × List String) := do
  -- The old leader (3) saved Shirley on just one disk. The north and
  -- south offices (1 and 2) can still elect a leader with only Dave.
  let north ← run (← State.start 3 [1, 2]) policy [
    .append "Dave", .sync 3, .fetch 1, .sync 1, .fetch 2, .sync 2, .advance 1,
    .append "Shirley", .sync 3, .configure 1 [1, 2]]

  -- Full replication refuses this write while the archive is outside
  -- the set. The pair can sync it and commit before Alice gets a reply.
  let saved ← match north.step policy 1 (.append "Steve") with
    | none => some north
    | some queued => run queued policy [.sync 1, .fetch 2, .sync 2, .advance 2]
  let first ← saved.read
  guard (saved.step policy 1 (.configure 3 [2, 3])).isNone

  let next ← match election with
    | .south => run saved policy [.crash 1, .configure 2 [2]]
    | .stale => do
      -- The failing variant gives the archive the high watermark from
      -- the pair without checking membership.
      let stopped ← saved.step policy 1 (.crash 1)
      pure { stopped with metadata := { stopped.metadata with epoch := 2, leader := 3, eligible := [2, 3] } }
    | .repair => do
      -- The archive loses its first fetch in a crash. Repeat the cut
      -- and fetch. Sync the whole suffix, including the pending name.
      let pending ← saved.step policy 1 (.append "Gus")
      guard (pending.step policy 1 (.configure 1 [3, 1, 2])).isNone
      let copied ← run pending policy [.truncate 3 1, .fetch 3]
      guard (copied.step policy 1 (.configure 1 [3, 1, 2])).isNone
      let restarted ← run copied policy [.crash 3, .restart 3]
      guard ((restarted.copies 3).log = ["Dave"])
      let joined ← restarted.rejoin policy 1 3 1
      guard ((joined.copies 3).saved = ["Dave", "Steve", "Gus"])
      run joined policy [.crash 1, .configure 3 [2, 3]]
  return (first, ← next.read)

private def showRun (label : String) (policy : Policy) (election : Election) : IO Unit := do
  let some (north, successor) := readings policy election
    | throw (IO.userError s!"{label}: election failed")
  IO.println s!"{label}: {String.intercalate " " north} | {String.intercalate " " successor}"

def main : IO Unit := do
  showRun "all" .all .south
  showRun "in-sync" (.inSync 2) .south
  showRun "stale" (.inSync 2) .stale
  showRun "repair" (.inSync 2) .repair
