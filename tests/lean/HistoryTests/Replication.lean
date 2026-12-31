import QuorumKit.SegmentedLog.History.Rejoin

/-!
# Which copy has offset one?

Give two disks a different record at the same offset. Only the one on
the in-sync pair commits. Exercise each guard before allowing the third
disk back into the in-sync set.
-/

namespace HistoryTests.Replication
open QuorumKit.SegmentedLog.Replication

private def pair := Policy.inSync 2

private def run (initial : State Nat) (policy : Policy) (actions : List (Action Nat)) :=
  actions.foldlM (fun s action => s.step policy s.metadata.epoch action) initial

-- A spare outside this assignment has no log in this group. A malformed
-- roster cannot turn into a two-disk group by repeating a name.
private def outsiders : Option Bool := do
  let group ← State.start 1 [2, 3]
  let actions : List (Action Nat) := [.fetch 4, .sync 4, .truncate 4 0, .crash 4, .restart 4]
  return actions.all fun action => (group.step pair 0 action).isNone

#guard outsiders == some true
#guard (State.start (α := Nat) 1 [1, 2]).isNone
#guard (State.start (α := Nat) 1 [2, 2]).isNone

private def first : Option (State Nat) := do
  run (← State.start 3 [1, 2]) .all [
    .append 41, .sync 3, .fetch 1, .sync 1, .fetch 2, .sync 2, .advance 1,
    .append 99, .sync 3, .configure 1 [1, 2]]

private def recover : Option (List Nat) := do
  let s ← first
  guard (s.step .all 1 (.append 42)).isNone
  guard (s.step pair 0 (.append 42)).isNone

  -- Replica 2 saw the second record in memory. Its crash loses that
  -- fetch. A second sync by the leader cannot speak for replica 2.
  let pending ← run s pair [.append 42, .sync 1, .fetch 2, .sync 1]
  guard ((pending.copies 2).log.length = 2)
  guard (pending.step pair 1 (.advance 2)).isNone
  let restarted ← run pending pair [.crash 2, .restart 2]
  guard ((restarted.copies 2).log = [41])

  -- Lose a member between admission and completion. A duplicate ID
  -- cannot fill the empty slot. Even a valid smaller set must wait.
  guard (restarted.step pair 1 (.configure 1 [1, 1])).isNone
  let alone ← restarted.step pair 1 (.configure 1 [1])
  guard (alone.step pair 2 (.advance 2)).isNone
  guard (alone.step pair 2 (.append 43)).isNone

  let saved ← run restarted pair [.fetch 2, .sync 2, .advance 2, .crash 1]
  guard saved.read.isNone
  guard (saved.step pair 1 (.configure 3 [3])).isNone
  guard (saved.step pair 1 (.configure 2 [2, 3])).isNone

  -- Log end 2 on disk 3 includes a divergent suffix. Truncate that
  -- suffix and fetch the new one. A fetch alone cannot qualify disk 3.
  let leader ← saved.step pair 1 (.configure 2 [2])
  guard (leader.read = some [41, 42])
  guard (leader.step pair 2 (.fetch 3)).isNone
  guard (leader.step pair 1 (.advance 2)).isNone
  let fetched ← run leader pair [.truncate 3 1, .fetch 3]
  guard (fetched.step pair 2 (.configure 2 [2, 3])).isNone
  let restored ← run fetched pair [.sync 3, .configure 2 [2, 3]]
  guard (restored.step pair 3 (.truncate 3 1)).isNone
  let next ← run restored pair [.append 43, .sync 2, .fetch 3, .sync 3, .advance 3, .configure 3 [3]]
  next.read

example : recover = some [41, 42, 43] := by decide

-- Disk 3 has 99 in place of 42. The leader has also queued 43. Try
-- to keep the divergent record, then keep just the shared record 41.
-- An election must leave 43 out of the reply even after disk 3 syncs it.
private def rejoin (cut : Nat) : Option (List Nat) := do
  let leader ← run (← first) pair [.append 42, .sync 1, .fetch 2, .sync 2, .advance 2, .append 43]
  guard (leader.rejoin pair 0 3 cut).isNone
  guard (leader.rejoin pair 1 2 cut).isNone
  guard (leader.rejoin pair 1 4 cut).isNone

  let archive ← leader.rejoin pair 1 3 cut
  guard ((archive.copies 3).saved = [41, 42, 43])
  guard (archive.rejoin pair 2 3 cut).isNone
  let alone ← run archive pair [.crash 1, .crash 2, .configure 3 [3]]
  alone.read

#guard rejoin 2 == none
#guard rejoin 1 == some [41, 42]
#guard rejoin 0 == some [41, 42]

-- Full replication loses availability until all three disks return.
private def full : Option (List Nat) := do
  let s ← first
  let restored ← run s .all [.truncate 3 1, .configure 1 [1, 2, 3], .append 42, .sync 1, .fetch 2, .sync 2]
  guard (restored.step .all 2 (.advance 2)).isNone
  let ready ← run restored .all [.fetch 3, .sync 3, .advance 2, .crash 1, .configure 2 [2, 3]]
  ready.read

example : full = some [41, 42] := by decide

-- Try every set of failed disks. The archive still has a divergent
-- suffix. Its extra record gives it no vote in the choice of leader.
private def elect (mask : Nat) : Option Bool := do
  let failed := [1, 2, 3].filter fun id => mask.testBit (id - 1)
  let s ← run (← first) pair (failed.map Action.crash)
  let live := [1, 2].filter fun id => !(failed.contains id)

  return [1, 2, 3].all fun id =>
    match s.step pair 1 (.configure id live) with
    | none => !(live.contains id)
    | some next =>
      -- A single survivor can read. Writing 42 needs both offices.
      let both := live.length == 2
      live.contains id && next.read == some [41] &&
        (next.step pair 2 (.append 42)).isSome == both &&
        (next.step .all 2 (.append 42)).isNone

#guard (List.range 8).all fun mask => elect mask == some true

-- A larger set cannot drop a slow member's ACK once two disks have
-- synced. The metadata group must commit a smaller set first.
private def slow : Option (List Nat) := do
  let initial ← State.start 1 [2, 3]
  let waiting ← run initial pair [.append 41, .sync 1, .fetch 2, .sync 2, .fetch 3]
  guard (waiting.step pair 0 (.advance 1)).isNone
  let smaller ← waiting.step pair 0 (.configure 2 [1, 2])
  guard (smaller.step pair 0 (.advance 1)).isNone
  guard (smaller.step .all 1 (.advance 1)).isNone
  let done ← smaller.step pair 1 (.advance 1)
  done.read

#guard slow == some [41]

end HistoryTests.Replication
