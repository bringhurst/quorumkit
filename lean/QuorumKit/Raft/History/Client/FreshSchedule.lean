import QuorumKit.Raft.History.Client.FreshClient
import QuorumKit.Raft.History.Client.ScheduleOwnership

/-!
# Replay writes and fresh quorum reads

Each committed command goes into the run. Put a read after the write at
its observed index and before the next index. A read does not consume a
slot in the log. Other callers can read the same prefix.
-/

namespace QuorumKit.Raft.History.Client.Fresh

variable {α : Type}

def State.schedule (state : State α) : List (Scheduled α) :=
  scheduleFrom (state.replies.filterMap Reply.observation) 0 (committedEntries state.client.app.cluster.commits)

/-- Replaying the write prefix and the observed reads gives every value
in the schedule, including reads that observed the same index. -/
theorem Reached.execute_schedule {voters} {machine : Machine α} {state : State α}
    (reached : Reached voters machine state) :
    machine.executeAll machine.initial (state.schedule.map Scheduled.call) =
      ((committedEntries state.client.app.cluster.commits).foldl machine.apply machine.initial,
        state.schedule.map Scheduled.answer) := by
  unfold State.schedule
  apply execute_schedule_from
  intro read member _ _
  obtain ⟨reply, recorded, observed⟩ := List.mem_filterMap.mp member

  -- Recover the state seen at the read index. Replaying just that prefix must give the
  -- caller the same answer.
  have agrees := (reached.read_reply_agrees recorded).2.2.2
  cases result : reply.result with
  | written => simp [Reply.observation, result] at observed
  | value value =>
      simp [Reply.observation, result] at observed
      subst read
      simpa [Reply.agreesWith, result] using agrees

/-- The client path never answers a read through a log entry. -/
theorem Reached.write_replies {voters} {machine : Machine α} {state : State α} (reached : Reached voters machine state)
    {reply : Reply α} (recorded : reply ∈ state.client.replies) : reply.result = .written := by
  induction reached with
  | initial => simp at recorded
  | next _ step ih =>
      cases step with
      | invokeRead taken => exact ih (step_replies taken ▸ recorded)
      | replyRead => exact ih recorded
      | writeStep action allowed taken =>
          cases action with
          | drive _ | invoke _ | submit _ _ => exact ih (step_replies taken ▸ recorded)
          | respond id =>
              obtain ⟨operation, proposal, entry, submitted, _, _, _, added⟩ := response_source taken
              rw [added] at recorded
              rcases List.mem_cons.mp recorded with rfl | older
              · obtain ⟨value, phase, slot⟩ := allowed
                have write := congrArg Request.operation (Option.some.inj (submitted.symm.trans slot))
                change operation = .write value at write
                subst operation
                rfl
              · exact ih older

/-- Every response appears in the sequential run with its original ID,
index and value. A write that did not answer still enters at its log slot. -/
theorem Reached.reply_in_schedule {voters} {machine : Machine α} {state : State α}
    (reached : Reached voters machine state) {reply : Reply α}
    (recorded : reply ∈ state.replies ∨ reply ∈ state.client.replies) :
    ∃ event ∈ state.schedule, event.Assigned state.client reply.id ∧ event.index = reply.index ∧
      event.answer = reply.result := by
  rcases recorded with read | written
  · obtain ⟨_, positive, fits, agrees⟩ := reached.read_reply_agrees read
    let value := ((committedEntries state.client.app.cluster.commits).take reply.index).foldl machine.apply machine.initial
    let observed : ReadObservation α := ⟨reply.id, reply.index, value⟩
    change reply.result = .value value at agrees
    have observation : reply.observation = some observed := by simp [Reply.observation, agrees, observed]
    refine ⟨.read observed, read_mem_scheduleFrom.mpr ?_, rfl, rfl, agrees.symm⟩
    exact ⟨List.mem_filterMap.mpr ⟨reply, read, observation⟩, positive, by simpa using fits⟩
  · obtain ⟨event, member, owns, position, answer⟩ := reached.client_reached.reply_in_schedule written
    have result := reached.write_replies written
    cases event with
    | read observation => simp [Scheduled.answer, result] at answer
    | write index value =>
        exact ⟨.write index value, write_mem_scheduleFrom.mpr (write_mem_scheduleFrom.mp member), owns, position, answer⟩

theorem write_in_client_schedule {state : State α} {index value}
    (member : .write index value ∈ state.schedule) : .write index value ∈ state.client.schedule :=
  write_mem_scheduleFrom.mpr (write_mem_scheduleFrom.mp member)

/-- Each event names a unique slot. For a write, it is the owner of the
committed entry, even if the caller did not see a reply. -/
theorem Reached.schedule_owner {voters} {machine : Machine α} {state : State α} (reached : Reached voters machine state)
    {event : Scheduled α} (member : event ∈ state.schedule) :
    ∃ id, event.Assigned state.client id ∧ ∀ other, event.Assigned state.client other → other = id := by
  cases event with
  | write _ _ => exact reached.client_reached.schedule_owner (write_in_client_schedule member)
  | read observation => exact ⟨observation.id, rfl, fun _ same => same.symm⟩

private theorem observation_id {reply : Reply α} {observation : ReadObservation α}
    (observed : reply.observation = some observation) : observation.id = reply.id := by
  cases result : reply.result <;> simp [Reply.observation, result] at observed
  subst observation
  rfl

private theorem Reached.observations_distinct {voters} {machine : Machine α} {state : State α}
    (reached : Reached voters machine state) :
    (state.replies.filterMap Reply.observation).Pairwise (fun a b => a.id ≠ b.id) := by
  -- Several reads may see the same value at the same index. Use their IDs to tell them
  -- apart.
  have distinct := List.pairwise_map.mp reached.read_replies_once
  apply distinct.filterMap Reply.observation
  intro left right different a first b second
  simpa only [observation_id first, observation_id second] using different

/-- The same slot cannot occur at two positions, even if neither copy
would change the machine state. -/
theorem Reached.schedule_owner_injective {voters} {machine : Machine α} {state : State α}
    (reached : Reached voters machine state) {a b : Scheduled α} {id : Nat}
    (memberA : a ∈ state.schedule) (memberB : b ∈ state.schedule)
    (ownsA : a.Assigned state.client id) (ownsB : b.Assigned state.client id) : a = b := by
  have incompatible {index value} {observation : ReadObservation α}
      (read : .read observation ∈ state.schedule) (idEq : observation.id = id)
      (write : (Scheduled.write index value).Assigned state.client id) : False := by
    obtain ⟨reply, member, observed⟩ := List.mem_filterMap.mp (read_mem_scheduleFrom.mp read).1
    obtain ⟨⟨call, invoked, named, _⟩, _⟩ := reached.read_reply_agrees member
    have readSlot := (reached.call_slot invoked).2
    obtain ⟨_, proposal, _, _, _⟩ := write
    rw [named, ← observation_id observed, idEq] at readSlot
    simp [Client.State.proposalFor, readSlot, Phase.proposal] at proposal
  cases a with
  | write _ _ =>
      cases b with
      | write _ _ =>
          exact reached.client_reached.schedule_owner_injective (write_in_client_schedule memberA)
            (write_in_client_schedule memberB) ownsA ownsB
      | read _ => exact False.elim (incompatible memberB ownsB ownsA)
  | read a =>
      cases b with
      | write _ _ => exact False.elim (incompatible memberA ownsA ownsB)
      | read b =>
          have distinct := reached.observations_distinct.imp (S := fun a b => a.id = b.id → a = b)
            (fun different same => False.elim (different same))
          have equal := List.Pairwise.forall_of_forall_of_flip (fun _ _ _ => rfl) distinct
            (distinct.imp (fun same ids => (same ids.symm).symm))
            (read_mem_scheduleFrom.mp memberA).1 (read_mem_scheduleFrom.mp memberB).1
            ((show a.id = id from ownsA).trans (show b.id = id from ownsB).symm)
          rw [equal]

theorem Reached.schedule_nodup {voters} {machine : Machine α} {state : State α}
    (reached : Reached voters machine state) : state.schedule.Nodup :=
  Client.schedule_nodup (reached.observations_distinct.imp (fun different same => different (congrArg ReadObservation.id same))) _ _

end QuorumKit.Raft.History.Client.Fresh
