import QuorumKit.Raft.History.Client.SequentialHistory

/-!
# Request IDs in a sequential run

A write uses the request slot that owns its committed entry. A read uses
the slot that returned its observed value. A write needs no reply to have
an owner.
-/

namespace QuorumKit.Raft.History.Client

/-- Name the client request for a call in the commit schedule. -/
def Scheduled.Assigned (state : State α) (id : Nat) : Scheduled α → Prop
  | .write index value => ∃ write, state.proposalFor id = some write ∧
      (committedEntries state.app.cluster.commits)[write.prior.length]? = some write.entry ∧
      write.prior.length + 1 = index ∧ write.entry.command = value + 1
  | .read observation => observation.id = id

/-- Every scheduled call names one request slot. -/
theorem Reached.schedule_owner {voters} {machine : Machine α} {state event}
    (reached : Reached voters machine state) (member : event ∈ state.schedule) :
    ∃ id, event.Assigned state id ∧ ∀ other, event.Assigned state other → other = id := by
  cases event with
  | read observation => exact ⟨observation.id, rfl, fun _ same => same.symm⟩
  | write index value =>
    obtain ⟨offset, entry, committed, command, position⟩ := write_mem_scheduleFrom.mp member
    obtain ⟨id, write, owned, slot, stored, unique⟩ := reached.committed_owner committed
    simp only [Nat.zero_add] at position
    refine ⟨id, ⟨write, owned, ?_, by omega, (congrArg Entry.command stored).trans command⟩, ?_⟩
    · rwa [slot, stored]
    · rintro other ⟨proposal, assigned, present, atIndex, _⟩
      have sameSlot : proposal.prior.length = offset := by omega
      rw [sameSlot, committed] at present
      exact unique other proposal assigned sameSlot (congrArg Entry.term (Option.some.inj present).symm)

/-- Include every recorded result in the sequential run. The write uses
its committed index. The read uses the prefix that it observed. -/
theorem Reached.reply_in_schedule {voters} {machine : Machine α} {state reply}
    (reached : Reached voters machine state) (recorded : reply ∈ state.replies) :
    ∃ event ∈ state.schedule, event.Assigned state reply.id ∧ event.index = reply.index ∧
      event.answer = reply.result := by
  -- Start with the request ID on the reply. Its slot names the write that put this call in
  -- the schedule.
  obtain ⟨operation, write, slot⟩ := reached.reply_slots.2 reply recorded
  have assigned : state.proposalFor reply.id = some write := by simp [State.proposalFor, slot.answered, Phase.proposal]
  cases operation with
  | write value =>
    obtain ⟨written, atIndex⟩ := slot.position
    obtain ⟨_, request, lookup, _, _, command, _, _⟩ :=
      (Reached.initial : Reached voters machine {}).proposal_invoked_from reached.from_initial (Nat.zero_le _) assigned
    rw [slot.answered] at lookup
    cases Option.some.inj lookup
    refine ⟨.write reply.index value, write_mem_scheduleFrom.mpr ?_, ⟨write, assigned, slot.committed, atIndex.symm,
      command⟩, rfl, written.symm⟩
    exact ⟨write.prior.length, write.entry, slot.committed, command, by simpa using atIndex⟩
  | read =>
    obtain ⟨⟨value, returned⟩, _⟩ := slot.position
    have observation : reply.observation = some ⟨reply.id, reply.index, value⟩ := by simp [Reply.observation, returned]
    exact ⟨.read _, reached.read_is_scheduled recorded observation, rfl, rfl, returned.symm⟩

private theorem observation_id {reply : Reply α} {observation : ReadObservation α}
    (observed : reply.observation = some observation) : observation.id = reply.id := by
  cases result : reply.result <;> simp [Reply.observation, result] at observed
  subst observation
  rfl

theorem Reached.observation_source {voters} {machine : Machine α} {state observation}
    (reached : Reached voters machine state) (member : Scheduled.read observation ∈ state.schedule) :
    ∃ reply ∈ state.replies, ∃ write, reply.observation = some observation ∧ ReplySlot state reply .read write := by
  obtain ⟨selected, _, _⟩ := read_mem_scheduleFrom.mp member
  obtain ⟨reply, recorded, observed⟩ := List.mem_filterMap.mp selected
  obtain ⟨operation, write, slot⟩ := reached.reply_slots.2 reply recorded
  cases operation with
  | write _ => simp [Reply.observation, slot.position.1] at observed
  | read => exact ⟨reply, recorded, write, observed, slot⟩

/-- All calls in the sequential run were invoked in the client history. -/
theorem Reached.scheduled_invocation {voters} {machine : Machine α} {state id event}
    (reached : Reached voters machine state) (member : event ∈ state.schedule)
    (owned : event.Assigned state id) : ∃ invocation, InvokedAt voters machine invocation state id event.call := by
  cases event with
  | write index value =>
    obtain ⟨write, assigned, _, _, encoded⟩ := owned
    obtain ⟨invocation, operation, began, command, _⟩ := reached.proposal_invoked assigned
    cases operation with
    | read => simp [Operation.command, encoded] at command
    | write other =>
      simp [Operation.command, encoded] at command
      subst other
      exact ⟨invocation, began⟩
  | read observation =>
    change observation.id = id at owned
    subst id
    obtain ⟨reply, _, write, observed, slot⟩ := reached.observation_source member
    have assigned : state.proposalFor reply.id = some write := by simp [State.proposalFor, slot.answered, Phase.proposal]
    obtain ⟨invocation, request, lookup, _, began, _, _, _⟩ :=
      (Reached.initial : Reached voters machine {}).proposal_invoked_from reached.from_initial (Nat.zero_le _) assigned
    rw [slot.answered] at lookup
    cases Option.some.inj lookup
    exact ⟨invocation, observation_id observed ▸ began⟩

private theorem Reached.read_ids_distinct {voters} {machine : Machine α} {state}
    (reached : Reached voters machine state) :
    (state.replies.filterMap Reply.observation).Pairwise (fun a b => a.id ≠ b.id) := by
  have distinct := List.pairwise_map.mp reached.reply_slots.1
  apply distinct.filterMap Reply.observation
  intro left right different a observedA b observedB
  simpa only [observation_id observedA, observation_id observedB] using different

private theorem Reached.proposal_for_read {voters} {machine : Machine α} {state observation}
    (reached : Reached voters machine state) (member : Scheduled.read observation ∈ state.schedule) :
    ∃ write, state.proposalFor observation.id = some write ∧ write.entry.command = 0 := by
  obtain ⟨reply, _, write, observed, slot⟩ := reached.observation_source member
  have assigned : state.proposalFor reply.id = some write := by simp [State.proposalFor, slot.answered, Phase.proposal]
  obtain ⟨_, request, lookup, _, _, command, _, _⟩ :=
    (Reached.initial : Reached voters machine {}).proposal_invoked_from reached.from_initial (Nat.zero_le _) assigned
  rw [slot.answered] at lookup
  cases Option.some.inj lookup
  exact ⟨write, observation_id observed ▸ assigned, command⟩

/-- Two scheduled calls cannot use the same request slot. -/
theorem Reached.schedule_owner_injective {voters} {machine : Machine α} {state id a b}
    (reached : Reached voters machine state) (memberA : a ∈ state.schedule) (memberB : b ∈ state.schedule)
    (ownerA : a.Assigned state id) (ownerB : b.Assigned state id) : a = b := by
  have readWrite {index value} {observation : ReadObservation α} (read : Scheduled.read observation ∈ state.schedule)
      (readId : observation.id = id) (written : (Scheduled.write index value).Assigned state id) : False := by
    -- A read owns a barrier entry. If a write owned the same proposal, its command would
    -- have to encode a barrier too.
    obtain ⟨readProposal, readAssigned, noop⟩ := reached.proposal_for_read read
    obtain ⟨write, assigned, _, _, command⟩ := written
    rw [readId, assigned] at readAssigned
    cases Option.some.inj readAssigned
    omega
  cases a with
  | write index value =>
    cases b with
    | read observation => exact False.elim (readWrite memberB ownerB ownerA)
    | write otherIndex otherValue =>
      obtain ⟨writeA, assignedA, _, positionA, encodedA⟩ := ownerA
      obtain ⟨writeB, assignedB, _, positionB, encodedB⟩ := ownerB
      rw [assignedA] at assignedB
      cases Option.some.inj assignedB
      congr <;> omega
  | read a =>
    cases b with
    | write index value => exact False.elim (readWrite memberA ownerA ownerB)
    | read b =>
      have inA := (read_mem_scheduleFrom.mp memberA).1
      have inB := (read_mem_scheduleFrom.mp memberB).1
      have idEq : a.id = b.id := (show a.id = id from ownerA).trans (show b.id = id from ownerB).symm
      have distinct := reached.read_ids_distinct
      have related := distinct.imp (S := fun a b => a.id = b.id → a = b)
        (fun different same => False.elim (different same))
      have equal := List.Pairwise.forall_of_forall_of_flip (fun _ _ _ => rfl) related
        (related.imp (fun same ids => (same ids.symm).symm)) inA inB idEq
      rw [equal]

/-- The schedule lists each call once. Together with uniqueness of each
call's owner, this prevents duplicate execution of a request slot. -/
theorem Reached.schedule_nodup {voters} {machine : Machine α} {state}
    (reached : Reached voters machine state) : state.schedule.Nodup :=
  Client.schedule_nodup (reached.read_ids_distinct.imp (fun different same => different (congrArg ReadObservation.id same))) _ _

end QuorumKit.Raft.History.Client
