import QuorumKit.Raft.History.Client.FreshSchedule
import QuorumKit.Raft.History.Client.ClientLinearizability

/-!
# Real time with fresh quorum reads

A write invoked after a reply commits at a later index. A fresh read
can return at the same index. The later invocation uses a higher ID,
so the schedule puts it after the earlier reply even at a tie.
-/

namespace QuorumKit.Raft.History.Client.Fresh

variable {α : Type}

inductive Continues (voters : List Peer) (machine : Machine α) (first : State α) : State α → Prop where
  | here : Continues voters machine first first
  | next {before after} (prior : Continues voters machine first before) (taken : Step voters machine before after) :
      Continues voters machine first after

theorem Continues.reached {voters} {machine : Machine α} {first last}
    (path : Continues voters machine first last) (reached : Reached voters machine first) : Reached voters machine last := by
  induction path with
  | here => exact reached
  | next _ step ih => exact .next ih step

theorem Continues.client {voters} {machine : Machine α} {first last} (path : Continues voters machine first last) :
    Client.Continues voters machine first.client last.client := by
  induction path with
  | here => exact .here
  | next _ step ih =>
      cases step with
      | writeStep action _ taken => exact .next ih action taken
      | invokeRead taken => exact .next ih (.invoke .read) taken
      | replyRead => exact ih

/-- If the read slot was unused at the earlier state, the call was added
along this part of the history. -/
theorem Continues.invoked_read {voters} {machine : Machine α} {first last}
    (path : Continues voters machine first last) (reached : Reached voters machine first) {call : Client.State α}
    (unused : first.client.nextId ≤ call.nextId) (member : call ∈ last.calls) :
    Client.Continues voters machine first.client call := by
  -- Keep the read's invocation as we extend the history. We will need the start of the call
  -- when we place its reply.
  induction path with
  | here => exact False.elim (Nat.not_lt_of_ge unused (reached.call_slot member).1)
  | next prior step ih =>
      cases step with
      | writeStep | replyRead => exact ih member
      | invokeRead _ =>
          rcases List.mem_cons.mp member with rfl | older
          · exact prior.client
          · exact ih older

def State.replied (state : State α) (reply : Reply α) : Prop := reply ∈ state.replies ∨ reply ∈ state.client.replies

theorem Continues.keeps_reply {voters} {machine : Machine α} {first last reply}
    (later : Continues voters machine first last) (recorded : first.replied reply) : last.replied reply := by
  rcases recorded with read | write
  · apply Or.inl
    induction later with
    | here => exact read
    | next _ step ih =>
        cases step with
        | writeStep | invokeRead => exact ih
        | replyRead => exact List.mem_cons_of_mem _ ih
  · exact Or.inr (later.client.keeps_reply write)

/-- By the time a caller sees a reply, its slot is in use and every entry
through the reply's index has committed. -/
theorem Reached.reply_before_counter {voters} {machine : Machine α} {state reply}
    (reached : Reached voters machine state) (recorded : state.replied reply) :
    reply.id < state.client.nextId ∧ reply.index ≤ (committedEntries state.client.app.cluster.commits).length := by
  rcases recorded with read | write
  · obtain ⟨⟨call, invoked, id, _⟩, _, fits, _⟩ := reached.read_reply_agrees read
    exact ⟨id ▸ (reached.call_slot invoked).1, fits⟩
  · obtain ⟨_, _, slot⟩ := reached.client_reached.reply_slots.2 reply write
    obtain ⟨_, fits, _⟩ := reached.client_reached.completed_replies write
    exact ⟨reached.client_reached.request_id_lt slot.answered, fits.2⟩

private theorem Scheduled.not_reversed {a b : Scheduled α} {firstId secondId : Nat} {state : Client.State α}
    (first : a.Assigned state firstId) (second : b.Assigned state secondId) (ids : firstId < secondId)
    (ahead : a.index ≤ b.index) (tied : a.index = b.index → ∃ read, b = .read read) :
    ¬(b.index < a.index ∨ b.index = a.index ∧ b.sameIndexOrder a) := by
  rintro (behind | ⟨same, order⟩)
  · exact Nat.not_lt_of_ge ahead behind
  · obtain ⟨read, rfl⟩ := tied same.symm
    cases a with
    | write _ _ => exact order
    | read observed =>
        change read.id ≤ observed.id at order
        exact Nat.not_le_of_gt ids ((show read.id = secondId from second) ▸ (show observed.id = firstId from first) ▸ order)

/-- A reply that arrived before another call's invocation must be earlier
in the run. The later call may be a write with no reply or a read at the
same index. -/
theorem scheduled_in_real_time {voters} {machine : Machine α} {before last : State α} {reply : Reply α} {secondId left right}
    (reached : Reached voters machine before) (recorded : before.replied reply)
    (later : Continues voters machine before last) (unused : before.client.nextId ≤ secondId)
    (i : left < last.schedule.length) (j : right < last.schedule.length)
    (first : last.schedule[left].Assigned last.client reply.id)
    (second : last.schedule[right].Assigned last.client secondId) : left < right := by
  let a := last.schedule[left]
  let b := last.schedule[right]
  have aMember : a ∈ last.schedule := List.getElem_mem i
  have bMember : b ∈ last.schedule := List.getElem_mem j
  have final := later.reached reached
  have ⟨older, fits⟩ := reached.reply_before_counter recorded
  have ids := Nat.lt_of_lt_of_le older unused
  obtain ⟨earlier, member, assigned, asSent, _⟩ := final.reply_in_schedule (later.keeps_reply recorded)
  have indexEq : a.index = reply.index := (congrArg Scheduled.index (final.schedule_owner_injective aMember member first assigned)).trans asSent
  have position : a.index ≤ b.index ∧ (a.index = b.index → ∃ read, b = .read read) := by
    rw [indexEq]
    cases event : b with
    | write index value =>
        have inClient := write_in_client_schedule (event ▸ bMember)
        have strictly := reached.client_reached.scheduled_past_commit later.client unused inClient (event ▸ second)
        exact ⟨Nat.le_of_lt (Nat.lt_of_le_of_lt fits strictly), fun same => False.elim (Nat.not_lt_of_ge (Nat.le_of_eq same.symm)
          (Nat.lt_of_le_of_lt fits strictly))⟩
    | read read =>
        have observed := (read_mem_scheduleFrom.mp (event ▸ bMember)).1
        obtain ⟨response, received, selected⟩ := List.mem_filterMap.mp observed
        have ⟨⟨call, invoked, id, covers⟩, _⟩ := final.read_reply_agrees received
        cases result : response.result <;> simp [Reply.observation, result] at selected
        subst read
        have assigned : b.Assigned last.client secondId := second
        rw [event] at assigned
        have same : response.id = secondId := assigned
        have when := later.invoked_read reached (by rwa [id, same]) invoked
        have grows := when.cluster_continues.committed_entries_grow reached.client_reached.application_reached.cluster_reached
        exact ⟨Nat.le_trans fits (Nat.le_trans grows.length_le covers), fun _ => ⟨_, rfl⟩⟩
  have sorted := schedule_ordered_with_ties (last.replies.filterMap Reply.observation) 0
    (committedEntries last.client.app.cluster.commits)
  by_cases inOrder : left < right
  · exact inOrder
  · rcases Nat.eq_or_lt_of_le (Nat.le_of_not_gt inOrder) with same | reversed
    · subst right
      obtain ⟨_, _, unique⟩ := final.schedule_owner aMember
      exact False.elim (Nat.ne_of_lt ids ((unique _ first).trans (unique _ second).symm))
    · exact False.elim (Scheduled.not_reversed first second ids position.1 position.2
        (sorted.rel_getElem_of_lt j i reversed))

noncomputable def Reached.namedSchedule {voters} {machine : Machine α} {state}
    (reached : Reached voters machine state) : List (NamedCall α) :=
  state.schedule.attach.map fun event => ⟨(reached.schedule_owner event.property).choose, event.val⟩

@[simp] theorem Reached.namedSchedule_events {voters} {machine : Machine α} {state}
    (reached : Reached voters machine state) : reached.namedSchedule.map NamedCall.event = state.schedule := by
  simp [Reached.namedSchedule, List.map_map, Function.comp_def]

private theorem Reached.namedSchedule_owner {voters} {machine : Machine α} {state call}
    (reached : Reached voters machine state) (member : call ∈ reached.namedSchedule) :
    call.event ∈ state.schedule ∧ call.event.Assigned state.client call.id := by
  obtain ⟨event, _, rfl⟩ := List.mem_map.mp member
  exact ⟨event.property, (reached.schedule_owner event.property).choose_spec.1⟩

/-- The slot behind a scheduled call names an actual client invocation. -/
def State.invoked (state : State α) (voters : List Peer) (machine : Machine α) (call : NamedCall α) : Prop :=
  match call.event with
  | .write _ value => ∃ invoked, InvokedAt voters machine invoked state.client call.id (.write value)
  | .read _ => ∃ invoked ∈ state.calls, invoked.nextId = call.id

private theorem Reached.scheduled_invocation {voters} {machine : Machine α} {state call}
    (reached : Reached voters machine state) (member : call ∈ reached.namedSchedule) :
    state.invoked voters machine call := by
  obtain ⟨scheduled, owns⟩ := reached.namedSchedule_owner member
  cases event : call.event with
  | write index value =>
      simp only [State.invoked, event]
      exact reached.client_reached.scheduled_invocation (write_in_client_schedule (event ▸ scheduled)) (event ▸ owns)
  | read observation =>
      obtain ⟨reply, recorded, observed⟩ := List.mem_filterMap.mp (read_mem_scheduleFrom.mp (event ▸ scheduled)).1

      -- Recover the invocation behind the observed value. Its ID tells us which call
      -- received the answer.
      obtain ⟨⟨invoked, started, id, _⟩, _⟩ := reached.read_reply_agrees recorded
      cases result : reply.result <;> simp [Reply.observation, result] at observed
      subst observation
      have assignment : call.event.Assigned state.client call.id := owns
      rw [event] at assignment
      simp only [State.invoked, event]
      exact ⟨invoked, started, id.trans assignment⟩

/-- The same sequential execution accounts for the committed state, the
replies, and the order of all nonoverlapping calls. -/
structure Linearization (voters : List Peer) (machine : Machine α) (state : State α) (calls : List (NamedCall α)) : Prop where
  schedule : calls.map NamedCall.event = state.schedule
  once : (calls.map NamedCall.id).Nodup
  invoked : ∀ call ∈ calls, state.invoked voters machine call
  answers : ∀ reply, state.replied reply → ∃ call ∈ calls, call.id = reply.id ∧ call.event.answer = reply.result
  run : machine.executeAll machine.initial (calls.map (fun call => call.event.call)) =
    ((committedEntries state.client.app.cluster.commits).foldl machine.apply machine.initial,
      calls.map (fun call => call.event.answer))
  realTime : ∀ {before reply secondId left right} (i : left < calls.length) (j : right < calls.length),
    Reached voters machine before → before.replied reply → Continues voters machine before state →
    before.client.nextId ≤ secondId → calls[left].id = reply.id → calls[right].id = secondId → left < right

/-- Fix the voter set and use one deterministic state machine. Every
reply from the fresh read model fits one real-time-ordered execution. -/
theorem Reached.linearizable {voters} {machine : Machine α} {state} (reached : Reached voters machine state) :
    Linearization voters machine state reached.namedSchedule := by
  refine ⟨reached.namedSchedule_events, ?_, fun _ member => reached.scheduled_invocation member, ?_, ?_, ?_⟩
  · have distinct := List.pairwise_map.mp (reached.namedSchedule_events ▸ reached.schedule_nodup :
      (reached.namedSchedule.map NamedCall.event).Nodup)
    apply List.pairwise_map.mpr (distinct.imp_of_mem ?_)
    intro a b memberA memberB different same
    have ⟨inA, assignedA⟩ := reached.namedSchedule_owner memberA
    have ⟨inB, assignedB⟩ := reached.namedSchedule_owner memberB
    exact different (reached.schedule_owner_injective inA inB assignedA (same.symm ▸ assignedB))
  · intro reply recorded
    obtain ⟨event, scheduled, owned, _, answer⟩ := reached.reply_in_schedule recorded
    rw [← reached.namedSchedule_events] at scheduled
    obtain ⟨call, member, rfl⟩ := List.mem_map.mp scheduled
    have ⟨inSchedule, named⟩ := reached.namedSchedule_owner member
    obtain ⟨_, _, unique⟩ := reached.schedule_owner inSchedule
    exact ⟨call, member, (unique _ named).trans (unique _ owned).symm, answer⟩
  · have run := reached.execute_schedule
    rw [← reached.namedSchedule_events] at run
    simpa only [List.map_map, Function.comp_def] using run
  · intro before reply secondId left right i j prior recorded later unused leftId rightId
    have owner {slot : Nat} (fits : slot < reached.namedSchedule.length) :
        ∃ within : slot < state.schedule.length,
          state.schedule[slot].Assigned state.client reached.namedSchedule[slot].id := by
      have mapped := reached.namedSchedule_events
      have within : slot < state.schedule.length := by
        rw [← mapped, List.length_map]
        exact fits
      have same := congrArg (fun events : List (Scheduled α) => events[slot]?) mapped
      rw [List.getElem?_map, List.getElem?_eq_getElem fits, List.getElem?_eq_getElem within, Option.map_some] at same
      exact ⟨within, Option.some.inj same ▸ (reached.namedSchedule_owner (List.getElem_mem fits)).2⟩
    obtain ⟨li, leftOwner⟩ := owner i
    obtain ⟨ri, rightOwner⟩ := owner j
    exact scheduled_in_real_time prior recorded later unused li ri (leftId ▸ leftOwner) (rightId ▸ rightOwner)

end QuorumKit.Raft.History.Client.Fresh
