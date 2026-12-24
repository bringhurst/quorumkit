import QuorumKit.Raft.History.Model.AppendFailure

/-!
# Append storage completion

A host can write an append on an I/O worker and report the result on the
replica's serialized thread. Preparing the request leaves the replica's
view alone. It can have only one pending request. The host must defer
other changes to this replica while the request is pending.

A completion for the pending ticket either publishes the durable append
or stops the replica. A failed completion describes what a later reopen
can find on disk. It is a model input, not information a native store
has to report at the time of failure.
-/

namespace QuorumKit.Raft.History

structure AppendWrites where
  termAndVote : Option (UInt64 × Option Peer)
  suffix : Option (Nat × List Entry)

/-- The host saves term and vote together before changing the suffix.
The keep count is the number of entries to leave on disk. -/
def Node.appendWrites (node : Node) (append : Append) : AppendWrites :=
  let (hard, edit) := node.planReceive append
  let termAndVote := if hard.term != node.hard.term || hard.votedFor != node.hard.votedFor then
    some (hard.term, hard.votedFor) else none
  let suffix := edit.bind fun edit =>
    if edit.log.skip < append.request.entries.length then
      some (edit.log.keep, append.request.entries.drop edit.log.skip)
    else none
  { termAndVote, suffix }

structure PendingAppend where
  ticket : Nat
  packet : Append

inductive AppendCompletion where
  | synced
  | failed (disk : AppendDisk)
  /-- The host canceled the job before it started any writes. -/
  | canceled

structure AppendReceiver where
  node : Node
  nextTicket : Nat := 0
  pending : Option PendingAppend := none

/-- Preparing a second append is forbidden until the first completes. -/
def AppendReceiver.prepare (receiver : AppendReceiver) (packet : Append) : Option AppendReceiver :=
  if receiver.node.online && receiver.pending.isNone then
    some { receiver with nextTicket := receiver.nextTicket + 1, pending := some ⟨receiver.nextTicket, packet⟩ }
  else none

def AppendReceiver.writes (receiver : AppendReceiver) : Option (Nat × AppendWrites) :=
  receiver.pending.map fun current => (current.ticket, receiver.node.appendWrites current.packet)

/-- Ignore a callback that does not name the pending write. On success,
apply the synchronous append transition. A failed write has no reply. -/
def AppendReceiver.complete (receiver : AppendReceiver) (ticket : Nat) (completion : AppendCompletion) :
    Option (AppendReceiver × Option Message) := do
  -- Pair the completion with the pending write before touching the node. A stale ticket
  -- cannot complete a new append.
  let current ← receiver.pending
  if current.ticket != ticket then none else
    let packet := current.packet
    match completion with
    | .synced =>
      let reply := (receiver.node.planReceive packet).2.map fun _ => Message.acknowledged packet
      some ({ receiver with node := receiver.node.receiveAppend packet, pending := none }, reply)
    | .failed disk => do
      let stopped ← receiver.node.afterFailedAppend packet disk
      some ({ receiver with node := stopped, pending := none }, none)
    | .canceled =>
      some ({ receiver with node := receiver.node.afterCrash, pending := none }, none)

/-- Reopen after I/O has stopped. Keep the ticket sequence so late
callbacks from before reopen cannot complete a new write. -/
def AppendReceiver.reopen (receiver : AppendReceiver) : Option AppendReceiver :=
  if !receiver.node.online && receiver.pending.isNone then
    some { receiver with node := { receiver.node with online := true } }
  else none

theorem prepare_only_stages {receiver next : AppendReceiver} {packet : Append}
    (taken : receiver.prepare packet = some next) :
    next.node = receiver.node ∧ next.pending = some ⟨receiver.nextTicket, packet⟩ ∧
      next.nextTicket = receiver.nextTicket + 1 := by
  unfold AppendReceiver.prepare at taken
  split at taken
  · obtain rfl := Option.some.inj taken
    exact ⟨rfl, rfl, rfl⟩
  · contradiction

theorem prepared_writes_match_plan {receiver next : AppendReceiver} {packet : Append}
    (taken : receiver.prepare packet = some next) :
    next.writes = some (receiver.nextTicket, receiver.node.appendWrites packet) := by
  obtain ⟨node, pending, _⟩ := prepare_only_stages taken
  simp [AppendReceiver.writes, pending, node]

theorem prepare_waits_for_completion {receiver : AppendReceiver} {current : PendingAppend}
    (pending : receiver.pending = some current) (packet : Append) : receiver.prepare packet = none := by
  simp [AppendReceiver.prepare, pending]

theorem complete_ignores_old_ticket {receiver : AppendReceiver} {current : PendingAppend} {ticket : Nat}
    (pending : receiver.pending = some current) (old : current.ticket ≠ ticket) (result : AppendCompletion) :
    receiver.complete ticket result = none := by
  simp [AppendReceiver.complete, pending, old]

theorem complete_synced_refines {receiver next : AppendReceiver} {current : PendingAppend} {reply : Option Message}
    (pending : receiver.pending = some current)
    (done : receiver.complete current.ticket .synced = some (next, reply)) :
    next.node = receiver.node.receiveAppend current.packet ∧ next.pending = none ∧
      next.nextTicket = receiver.nextTicket ∧
      reply = (receiver.node.planReceive current.packet).2.map (fun _ => .acknowledged current.packet) := by
  simp [AppendReceiver.complete, pending] at done
  obtain ⟨rfl, rfl⟩ := done
  exact ⟨rfl, rfl, rfl, rfl⟩

theorem complete_failed_refines {receiver next : AppendReceiver} {current : PendingAppend}
    {disk : AppendDisk} {reply : Option Message} (pending : receiver.pending = some current)
    (done : receiver.complete current.ticket (.failed disk) = some (next, reply)) :
    receiver.node.afterFailedAppend current.packet disk = some next.node ∧ next.pending = none ∧
      next.nextTicket = receiver.nextTicket ∧ reply = none := by
  cases failed : receiver.node.afterFailedAppend current.packet disk with
  | none => simp [AppendReceiver.complete, pending, failed] at done
  | some stopped =>
    simp [AppendReceiver.complete, pending, failed] at done
    obtain ⟨rfl, rfl⟩ := done
    exact ⟨rfl, rfl, rfl, rfl⟩

/-- Project the receiver and its reply back into the cluster. The packet
in the pending job identifies the destination of the edit. -/
def AppendReceiver.finishIn (receiver : AppendReceiver) (cluster : Cluster) (ticket : Nat)
    (completion : AppendCompletion) : Option Cluster := do
  let current ← receiver.pending

  -- Finish the local write first. Only its result tells us whether we have a reply to put
  -- on the network.
  let (next, reply) ← receiver.complete ticket completion
  let updated := cluster.update current.packet.recipient next.node
  some { updated with network := reply.toList ++ cluster.network }

/-- A matching completion accounts for one cluster step. The receiver
has not changed while the host was writing. The request can have moved
to a different network slot. A canceled job takes the crash step with
no disk changes and no reply. -/
theorem finish_in_refines {voters : List Peer} {cluster after : Cluster} {receiver : AppendReceiver}
    {current : PendingAppend} {slot ticket : Nat} {completion : AppendCompletion}
    (pending : receiver.pending = some current)
    (frozen : receiver.node = cluster.nodes current.packet.recipient)
    (online : receiver.node.online = true)
    (queued : cluster.network[slot]? = some (.append current.packet))
    (finished : receiver.finishIn cluster ticket completion = some after) : StorageContinues voters cluster after := by
  by_cases same : current.ticket = ticket
  · subst ticket
    have running : (cluster.nodes current.packet.recipient).online = true := frozen ▸ online
    cases completion with
    | synced =>
      simp [AppendReceiver.finishIn, AppendReceiver.complete, pending, frozen] at finished
      subst after
      apply StorageContinues.next .here (.append slot)
      cases planned : ((cluster.nodes current.packet.recipient).planReceive current.packet).2 <;>
        simp [step, queued, running, Cluster.handleAppend, planned]
    | failed disk =>
      cases written : receiver.node.afterFailedAppend current.packet disk with
      | none => simp [AppendReceiver.finishIn, AppendReceiver.complete, pending, written] at finished
      | some stopped =>
        simp [AppendReceiver.finishIn, AppendReceiver.complete, pending, written] at finished
        subst after
        exact .appendFailure .here slot disk (by simp [failAppend, queued, ← frozen, online, written, Cluster.update])
    | canceled =>
      simp [AppendReceiver.finishIn, AppendReceiver.complete, pending, frozen] at finished
      subst after
      exact .next .here (.crash current.packet.recipient) rfl
  · simp [AppendReceiver.finishIn, AppendReceiver.complete, pending, same] at finished

theorem finish_in_ignores_old_ticket {receiver : AppendReceiver} {current : PendingAppend} {ticket : Nat}
    (pending : receiver.pending = some current) (old : current.ticket ≠ ticket) (cluster : Cluster)
    (completion : AppendCompletion) : receiver.finishIn cluster ticket completion = none := by
  simp [AppendReceiver.finishIn, pending, complete_ignores_old_ticket pending old]

theorem reopen_waits_for_completion {receiver : AppendReceiver} {current : PendingAppend}
    (pending : receiver.pending = some current) : receiver.reopen = none := by
  simp [AppendReceiver.reopen, pending]

theorem reopen_keeps_ticket {receiver next : AppendReceiver} (opened : receiver.reopen = some next) :
    next.nextTicket = receiver.nextTicket := by
  unfold AppendReceiver.reopen at opened
  split at opened
  · obtain rfl := Option.some.inj opened
    rfl
  · contradiction

end QuorumKit.Raft.History
