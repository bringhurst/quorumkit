import QuorumKit.ClusterHistory

namespace QuorumKit.ClusterHistory

private def register : Client.Machine Nat := { initial := 0, write := fun _ value => value }

private def writeCalled : Client.State Nat :=
  (Client.State.step [1, 2, 3] register {} (.invoke (.write 31))).getD {}

private def readCalled : Client.Fresh.State Nat :=
  { client := (writeCalled.step [1, 2, 3] register (.invoke .read)).getD {}, calls := [writeCalled] }

private theorem readCalled_reached : Client.Fresh.Reached [1, 2, 3] register readCalled :=
  .next (.next .initial (.writeStep (.invoke (.write 31)) trivial rfl)) (.invokeRead rfl)

example : readCalled.client.nextId = 2 ∧ writeCalled.nextId = 1 := by decide

example : ∃ calls, Client.Fresh.Linearization [1, 2, 3] register readCalled calls :=
  ⟨_, readCalled_reached.linearizable⟩

example : ¬ Client.Fresh.WritePath readCalled.client (.submit 1 1) := by
  have slot := (readCalled_reached.call_slot (call := writeCalled) (by simp [readCalled])).2
  change readCalled.client.requests 1 = some ⟨.read, .invoked⟩ at slot
  simp [Client.Fresh.WritePath, slot]

private def runClients (actions : List Client.Action) : Option (Client.State Nat) :=
  actions.foldlM (Client.State.step [1, 2, 3] register) {}

private def electedLeader : List Client.Action :=
  [.drive (.raft (.timeout 1)), .drive (.raft (.request 0)), .drive (.raft (.reply 0))]

example : (runClients (electedLeader ++ [.drive (.raft (.propose 1 31))])).isNone = true := by decide

private def submittedWrite : List Client.Action := electedLeader ++ [.invoke (.write 31), .submit 0 1]

example : (runClients (submittedWrite ++ [.submit 0 1])).isNone = true := by decide

example : (runClients (submittedWrite ++ [.respond 0])).isNone = true := by decide

private def writeApplied : List Client.Action := submittedWrite ++
  ([.sendAppend 1 2 0 1, .append 0, .appendReply 0, .advanceCommit 1] : List Action).map
    (fun action => .drive (.raft action)) ++ [.drive (.apply 1), .respond 0]

example : (runClients (writeApplied ++ [.respond 0])).isNone = true := by decide

/-- Both an unanswered write and a completed write keep the same owner
when the replica loses its applied state. -/
private def committedOwner (state : Client.State Nat) : Option Nat × List Nat × Nat :=
  ((state.proposalFor 0).map (fun proposal => proposal.entry.command),
    (committedEntries state.app.cluster.commits).map Entry.command, state.replies.length)

example : (runClients (writeApplied.dropLast ++ [.drive (.raft (.crash 1))])).map committedOwner =
    some (some 32, [32], 0) := by decide

example : (runClients (writeApplied ++ [.drive (.raft (.crash 1))])).map committedOwner =
    some (some 32, [32], 1) := by decide

private def pendingRead : List Client.Action := writeApplied ++ [.invoke .read, .submit 1 1]

example : (runClients (pendingRead ++ [.respond 1])).isNone = true := by decide

/-- The read's no-op and a concurrent write commit together. The read
observes the later write because it has already applied locally. -/
example : (runClients (pendingRead ++ [.invoke (.write 37), .submit 2 1] ++
    ([.sendAppend 1 2 1 2, .append 0, .appendReply 0, .advanceCommit 1] : List Action).map
      (fun action => .drive (.raft action)) ++ [.drive (.apply 1), .drive (.apply 1), .respond 1, .respond 2])).map
      Client.State.replies = some [⟨2, 3, .written⟩, ⟨1, 3, .value 37⟩, ⟨0, 1, .written⟩] := by decide

/-- A new leader replaces the read's uncommitted no-op. The old server
replays through the same index with a different term. The old read cannot
return that value as a response. -/
private def replacedRead : List Client.Action := pendingRead ++
  ([.crash 1, .timeout 2, .request 1, .reply 0] : List Action).map (fun action => .drive (.raft action)) ++
  [.invoke (.write 37), .submit 2 2] ++
  ([.restart 1, .sendAppend 2 1 1 1, .append 0, .appendReply 0, .advanceCommit 2,
    .sendAppend 2 1 2 0, .append 0] : List Action).map (fun action => .drive (.raft action)) ++
  [.drive (.apply 1), .drive (.apply 1), .drive (.apply 2), .drive (.apply 2), .respond 2]

example : (runClients replacedRead).map (fun state => (state.app.applied 1, state.replies)) =
    some (2, [⟨2, 2, .written⟩, ⟨0, 1, .written⟩]) := by decide

example : (runClients (replacedRead ++ [.respond 1])).isNone = true := by decide

/-- A fresh read starts after the new leader's write has answered. It
waits for a later index and returns the value from that leader's prefix. -/
private def readAfterFailover : List Client.Action := replacedRead ++ [.invoke .read, .submit 3 2] ++
  ([.sendAppend 2 1 2 1, .append 0, .appendReply 0, .advanceCommit 2] : List Action).map
    (fun action => .drive (.raft action)) ++ [.drive (.apply 2), .respond 3]

example : (runClients readAfterFailover).map Client.State.replies =
    some [⟨3, 3, .value 37⟩, ⟨2, 2, .written⟩, ⟨0, 1, .written⟩] := by decide

/-- Losing the applied sequence does not change earlier replies. The
committed prefix still gives the read's value. -/
example : (runClients (readAfterFailover ++ [.drive (.raft (.crash 2))])).map (fun state =>
    let reply := state.replies.head?
    let entries := committedEntries state.app.cluster.commits
    (state.app.applied 2, reply, entries.foldl register.apply register.initial)) =
    some (0, some ⟨3, 3, .value 37⟩, 37) := by decide

example : (runClients (readAfterFailover ++ [.drive (.raft (.crash 2)), .drive (.raft (.restart 2)),
    .respond 3])).isNone = true := by decide

example : register.executeAll register.initial [.write 0, .read, .write 37, .read, .read] =
    (37, [.written, .value 0, .written, .value 37, .value 37]) := by decide

example : (runClients readAfterFailover).map (fun state =>
    register.executeAll register.initial (Client.writeCalls (committedEntries state.app.cluster.commits) ++ [.read])) =
    some (37, [.written, .written, .value 37]) := by decide

/-- Both reads see the overlapping write. The write has no reply and is
already committed, so it comes before both reads in the schedule. -/
private def twoReadsSeePendingWrite : List Client.Action := pendingRead ++
  [.invoke (.write 37), .submit 2 1, .invoke .read, .submit 3 1] ++
  ([.sendAppend 1 2 1 3, .append 0, .appendReply 0, .advanceCommit 1] : List Action).map
    (fun action => .drive (.raft action)) ++ [.drive (.apply 1), .drive (.apply 1), .drive (.apply 1), .respond 1, .respond 3]

example : (runClients twoReadsSeePendingWrite).map Client.State.schedule =
    some [.write 1 31, .write 3 37, .read ⟨1, 4, 37⟩, .read ⟨3, 4, 37⟩] := by decide

example : (runClients twoReadsSeePendingWrite).map (fun state =>
    register.executeAll register.initial (state.schedule.map Client.Scheduled.call)) =
    some (37, [.written, .written, .value 37, .value 37]) := by decide

private def pendingAfterRead : List Client.Action := readAfterFailover ++ [.invoke (.write 41), .submit 4 2] ++
  ([.sendAppend 2 1 3 1, .append 0, .appendReply 0, .advanceCommit 2] : List Action).map
    (fun action => .drive (.raft action))

example : (runClients pendingAfterRead).map Client.State.schedule =
    some [.write 1 31, .write 2 37, .read ⟨3, 3, 37⟩, .write 4 41] := by decide

/-- Feed the replay function two read observations of the same prefix.
The reads take the same value in invocation order. The last write has
no reply and still participates. -/
example : (runClients pendingAfterRead).map (fun client =>
    (⟨client, [], [⟨8, 3, .value 37⟩, ⟨5, 3, .value 37⟩]⟩ : Client.Fresh.State Nat).schedule) =
    some [.write 1 31, .write 2 37, .read ⟨5, 3, 37⟩, .read ⟨8, 3, 37⟩, .write 4 41] := by decide

private theorem run_reached (actions : List Client.Action) {start last : Client.State Nat}
    (reached : Client.Reached [1, 2, 3] register start)
    (run : actions.foldlM (Client.State.step [1, 2, 3] register) start = some last) :
    Client.Reached [1, 2, 3] register last := by
  induction actions generalizing start with
  | nil =>
    simp at run
    exact run ▸ reached
  | cons action rest ih =>
    cases taken : start.step [1, 2, 3] register action with
    | none => simp [List.foldlM_cons, taken] at run
    | some next => exact ih (.next reached _ taken) (by simpa [List.foldlM_cons, taken] using run)

example {state} (run : runClients pendingAfterRead = some state) :
    ∃ calls, Client.Linearization [1, 2, 3] register state calls :=
  ⟨_, (run_reached pendingAfterRead .initial run).linearizable⟩

end QuorumKit.ClusterHistory
