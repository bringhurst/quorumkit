import QuorumKit.Raft.History.Client.ClientOwnership
import QuorumKit.Raft.History.Read.FreshReadReply

/-!
# Client calls that use fresh quorum reads

Writes still use the client model that waits for apply. A fresh read
gets an ID from the same counter and saves the state at invocation. It
does not submit a proposal. A response needs a quorum round after
invocation and a local apply position at or above the sampled index.

The history can record more than one read at the same applied index.
Only one response is allowed for each invocation.
-/

namespace QuorumKit.Raft.History.Client.Fresh

variable {α : Type}

structure State (α : Type) where
  client : Client.State α := {}
  calls : List (Client.State α) := []
  replies : List (Reply α) := []

/-- Use the existing client transitions for writes and Raft traffic.
A read slot can only finish through the fresh read transition. -/
def WritePath (state : Client.State α) : Action → Prop
  | .drive _ | .invoke (.write _) => True
  | .invoke .read => False
  | .submit id _ | .respond id => ∃ value phase, state.requests id = some ⟨.write value, phase⟩

inductive Step (voters : List Peer) (machine : Machine α) (before : State α) : State α → Prop where
  | writeStep {after : Client.State α} (action : Action)
      (writePath : WritePath before.client action) (taken : before.client.step voters machine action = some after) :
      Step voters machine before { before with client := after }
  | invokeRead {after : Client.State α} (taken : before.client.step voters machine (.invoke .read) = some after) :
      Step voters machine before { before with client := after, calls := before.client :: before.calls }
  | replyRead {call : Client.State α}
      (invoked : call ∈ before.calls) (pending : ∀ reply ∈ before.replies, reply.id ≠ call.nextId)
      {arrived checked : Cluster} (leader peer : Peer)
      (forward : StorageContinues voters call.app.cluster arrived)
      (confirm : StorageContinues voters arrived checked)
      (serve : StorageContinues voters checked before.client.app.cluster)
      (round : FreshReadRound voters arrived checked leader)
      (applied : (arrived.nodes leader).committed ≤ before.client.app.applied peer) :
      Step voters machine before { before with
        replies := replyFromReplica before.client.app machine peer call.nextId :: before.replies }

inductive Reached (voters : List Peer) (machine : Machine α) : State α → Prop where
  | initial : Reached voters machine {}
  | next {before after} (prior : Reached voters machine before) (taken : Step voters machine before after) :
      Reached voters machine after

/-- A fresh read leaves the executable write and apply path unchanged. -/
theorem Reached.client_reached {voters} {machine : Machine α} {state : State α}
    (reached : Reached voters machine state) : Client.Reached voters machine state.client := by
  -- Project the execution onto the client model. A step that only handles a fresh read can
  -- leave that model in place.
  induction reached with
  | initial => exact .initial
  | next _ step ih =>
      cases step with
      | writeStep action _ taken => exact .next ih action taken
      | invokeRead taken => exact .next ih (.invoke .read) taken
      | replyRead => exact ih

theorem Reached.call_reached {voters} {machine : Machine α} {state : State α}
    (reached : Reached voters machine state) {call : Client.State α} (member : call ∈ state.calls) :
    Client.Reached voters machine call := by
  induction reached with
  | initial => simp at member
  | next prior step ih =>
      cases step with
      | writeStep | replyRead => exact ih member
      | invokeRead _ =>
          rcases List.mem_cons.mp member with rfl | older
          · exact prior.client_reached
          · exact ih older

private theorem keep_read_slot {voters} {machine : Machine α} {before after : Client.State α} {id action}
    (taken : before.step voters machine action = some after) (allowed : WritePath before action)
    (older : id < before.nextId) (read : before.requests id = some ⟨.read, .invoked⟩) :
    after.requests id = some ⟨.read, .invoked⟩ := by
  have slot := Client.request_slot taken id
  cases action with
  | drive => exact slot.2.trans read
  | invoke => simpa [Nat.ne_of_lt older, read] using slot.2
  | submit other _ =>
      have different : id ≠ other := by
        rintro rfl
        obtain ⟨_, _, write⟩ := allowed
        simp [read] at write
      exact (slot.2 different).trans read
  | respond other =>
      have different : id ≠ other := by
        rintro rfl
        obtain ⟨_, _, write⟩ := allowed
        simp [read] at write
      simpa [different, read] using slot.2

/-- A fresh call uses the slot assigned at invocation. Later write steps
cannot change or reuse that slot. Only `replyRead` can answer the call. -/
theorem Reached.call_slot {voters} {machine : Machine α} {state : State α}
    (reached : Reached voters machine state) {call : Client.State α} (invoked : call ∈ state.calls) :
    call.nextId < state.client.nextId ∧ state.client.requests call.nextId = some ⟨.read, .invoked⟩ := by
  induction reached with
  | initial => simp at invoked
  | next _ step ih =>
      cases step with
      | writeStep action allowed taken =>
          have path := Client.Continues.next .here action taken
          obtain ⟨older, read⟩ := ih invoked
          exact ⟨Nat.lt_of_lt_of_le older path.nextId_le, keep_read_slot taken allowed older read⟩
      | invokeRead taken =>
          have slot := Client.request_slot taken call.nextId
          rcases List.mem_cons.mp invoked with rfl | older
          · simp [slot.1, slot.2]
          · obtain ⟨aged, read⟩ := ih older
            refine ⟨?_, by simpa [Nat.ne_of_lt aged, read] using slot.2⟩
            simpa [slot.1] using Nat.lt_trans aged (Nat.lt_succ_self _)
      | replyRead => exact ih invoked

/-- The counter gives each fresh invocation a different ID, even before
any read returns. -/
theorem Reached.read_calls_once {voters} {machine : Machine α} {state : State α}
    (reached : Reached voters machine state) : (state.calls.map Client.State.nextId).Nodup := by
  induction reached with
  | initial => simp
  | next prior step ih =>
      cases step with
      | writeStep | replyRead => exact ih
      | invokeRead _ =>
          simp only [List.map_cons, List.nodup_cons, List.mem_map]
          exact ⟨fun ⟨call, member, same⟩ => (Nat.ne_of_lt (prior.call_slot member).1) same, ih⟩

/-- A read ID can appear at most once in the response history. -/
theorem Reached.read_replies_once {voters} {machine : Machine α} {state : State α}
    (reached : Reached voters machine state) : (state.replies.map Reply.id).Nodup := by
  induction reached with
  | initial => simp
  | next _ step ih =>
      cases step with
      | writeStep | invokeRead => exact ih
      | replyRead _ pending _ _ _ _ _ _ _ =>
          simp only [List.map_cons, List.nodup_cons, List.mem_map]
          exact ⟨fun ⟨reply, member, same⟩ => pending reply member same, ih⟩

/-- Each read names its invocation and the applied prefix it observed.
Later writes can grow the committed log without changing that prefix. -/
theorem Reached.read_reply_agrees {voters} {machine : Machine α} {state : State α}
    (reached : Reached voters machine state) {reply : Reply α} (member : reply ∈ state.replies) :
    (∃ call ∈ state.calls, call.nextId = reply.id ∧ (committedEntries call.app.cluster.commits).length ≤ reply.index) ∧
    0 < reply.index ∧ reply.index ≤ (committedEntries state.client.app.cluster.commits).length ∧
      reply.agreesWith machine (committedEntries state.client.app.cluster.commits) .read := by
  -- A reply must point back to the read that asked for it. Follow the execution to the step
  -- that recorded the answer.
  induction reached with
  | initial => simp at member
  | next prior step ih =>
      have before := prior.client_reached.application_reached
      cases step with
      | writeStep action _ taken =>
          obtain ⟨call, positive, fits, agrees⟩ := ih member
          have path := Client.Continues.next .here action taken
          have longer := path.cluster_continues.committed_entries_grow before.cluster_reached
          exact ⟨call, positive, Nat.le_trans fits longer.length_le, Reply.agreesWith_extend agrees fits longer⟩
      | invokeRead taken =>
          obtain ⟨⟨call, invoked, id, covers⟩, positive, fits, agrees⟩ := ih member
          have path := Client.Continues.next .here (.invoke .read) taken
          have longer := path.cluster_continues.committed_entries_grow before.cluster_reached
          exact ⟨⟨call, List.mem_cons_of_mem _ invoked, id, covers⟩, positive, Nat.le_trans fits longer.length_le,
            Reply.agreesWith_extend agrees fits longer⟩
      | replyRead invoked _ leader peer forward confirm serve round applied =>
          rcases List.mem_cons.mp member with rfl | older
          · have call := (prior.call_reached invoked).application_reached.cluster_reached
            obtain ⟨positive, covers, _⟩ := fresh_read_response round call before forward confirm serve peer applied machine _
            obtain ⟨fits, agrees⟩ := replica_reply_agrees before .here machine peer _
            exact ⟨⟨_, invoked, rfl, covers⟩, positive, fits, agrees⟩
          · exact ih older

/-- A fresh reply and a write reply cannot use the same request ID. -/
theorem Reached.read_reply_differs_from_write {voters} {machine : Machine α} {state : State α}
    (reached : Reached voters machine state) {read write : Reply α}
    (readMember : read ∈ state.replies) (writeMember : write ∈ state.client.replies) : read.id ≠ write.id := by
  intro same
  obtain ⟨⟨call, invoked, id, _⟩, _⟩ := reached.read_reply_agrees readMember
  have reserved := (reached.call_slot invoked).2
  obtain ⟨_, _, writeSlot⟩ := reached.client_reached.reply_slots.2 write writeMember
  rw [id, same, writeSlot.answered] at reserved
  cases congrArg Request.phase (Option.some.inj reserved)

end QuorumKit.Raft.History.Client.Fresh
