import QuorumKit.Raft.History.Client.ScheduleOwnership

/-!
# Client real time

A reply can only be sent once its index commits. A request invoked after
that reply uses a proposal past the committed prefix at the reply. This
also orders a later write that commits without a reply.
-/

namespace QuorumKit.Raft.History.Client

theorem Continues.keeps_reply {voters} {machine : Machine α} {first last reply}
    (later : Continues voters machine first last) (recorded : reply ∈ first.replies) : reply ∈ last.replies := by
  induction later with
  | here => exact recorded
  | next _ action taken ih =>
    have replies := step_replies taken
    cases action with
    | drive _ | invoke _ | submit _ _ => exact replies.symm ▸ ih
    | respond _ =>
      obtain ⟨_, _, added⟩ := replies
      rw [added]
      exact List.mem_cons_of_mem _ ih

theorem Reached.scheduled_past_commit {voters} {machine : Machine α} {first last event id}
    (reached : Reached voters machine first) (later : Continues voters machine first last)
    (unused : first.nextId ≤ id) (member : event ∈ last.schedule) (assigned : event.Assigned last id) :
    (committedEntries first.app.cluster.commits).length < event.index := by
  have proposalAfter {write : Proposal} (owned : last.proposalFor id = some write)
      (committed : (committedEntries last.app.cluster.commits)[write.prior.length]? = some write.entry) :
      (committedEntries first.app.cluster.commits).length ≤ write.prior.length := by
    obtain ⟨call, _, _, beforeCall, began, _, fresh, proposed⟩ := reached.proposal_invoked_from later unused owned
    have earlier := (beforeCall.cluster_continues.committed_entries_grow reached.application_reached.cluster_reached).length_le
    exact Nat.le_trans earlier (began.continues.cluster_continues.new_proposal_after_invocation
      began.reached.application_reached.cluster_reached fresh proposed rfl committed)
  cases event with
  | write index value =>
    -- A write can appear in the schedule even if its reply was lost. Find its position from
    -- the proposal and commit.
    obtain ⟨write, owned, committed, indexEq, _⟩ := assigned
    have earlier := proposalAfter owned committed
    change _ < index
    omega
  | read observation =>
    obtain ⟨reply, _, write, observed, slot⟩ := (later.reached reached).observation_source member
    have lookup : last.proposalFor reply.id = some write := by simp [State.proposalFor, slot.answered, Phase.proposal]
    cases result : reply.result <;> simp [Reply.observation, result] at observed
    subst observation
    change reply.id = id at assigned
    have earlier := proposalAfter (assigned ▸ lookup) slot.committed
    exact Nat.lt_of_le_of_lt earlier slot.position.2

/-- A reply before another invocation comes before that operation in the
commit schedule. The later operation need not have returned. -/
theorem scheduled_in_real_time {voters} {machine : Machine α} {before after last firstId secondId a b}
    (reached : Reached voters machine before) (taken : before.step voters machine (.respond firstId) = some after)
    (later : Continues voters machine after last) (unused : after.nextId ≤ secondId)
    (memberA : a ∈ last.schedule) (memberB : b ∈ last.schedule)
    (assignedA : a.Assigned last firstId) (assignedB : b.Assigned last secondId) : a.index < b.index := by
  obtain ⟨reply, slot, added⟩ := step_replies taken
  obtain ⟨response, recorded, _, covered⟩ := response_index .initial reached.from_initial (Nat.zero_le _) taken
  have same := (List.cons.inj (recorded.symm.trans added)).1
  subst response
  have atLast := later.reached (Reached.next reached _ taken)
  have replied : reply ∈ last.replies := later.keeps_reply (added.symm ▸ List.mem_cons_self)
  obtain ⟨event, member, assigned, atIndex, _⟩ := atLast.reply_in_schedule replied
  have own := slot ▸ assigned
  have eventEq := atLast.schedule_owner_injective member memberA own assignedA
  rw [← eventEq, atIndex]
  exact Nat.lt_of_le_of_lt covered ((Reached.next reached _ taken).scheduled_past_commit later unused memberB assignedB)

/-- A call together with the slot that invoked it. -/
structure NamedCall (α : Type) where
  id : Nat
  event : Scheduled α

noncomputable def Reached.namedSchedule {voters} {machine : Machine α} {state}
    (reached : Reached voters machine state) : List (NamedCall α) :=
  state.schedule.attach.map fun event => ⟨(reached.schedule_owner event.property).choose, event.val⟩

@[simp] theorem Reached.namedSchedule_events {voters} {machine : Machine α} {state}
    (reached : Reached voters machine state) : reached.namedSchedule.map NamedCall.event = state.schedule := by
  simp [Reached.namedSchedule, List.map_map, Function.comp_def]

private theorem Reached.namedSchedule_owner {voters} {machine : Machine α} {state call}
    (reached : Reached voters machine state) (member : call ∈ reached.namedSchedule) :
    call.event ∈ state.schedule ∧ call.event.Assigned state call.id := by
  obtain ⟨event, _, rfl⟩ := List.mem_map.mp member
  exact ⟨event.property, (reached.schedule_owner event.property).choose_spec.1⟩

private theorem Reached.namedSchedule_nodup {voters} {machine : Machine α} {state}
    (reached : Reached voters machine state) : (reached.namedSchedule.map NamedCall.id).Nodup := by
  have distinct := List.pairwise_map.mp (reached.namedSchedule_events ▸ reached.schedule_nodup :
    (reached.namedSchedule.map NamedCall.event).Nodup)
  refine List.pairwise_map.mpr (distinct.imp_of_mem ?_)
  intro a b memberA memberB different same
  have ⟨inA, assignedA⟩ := reached.namedSchedule_owner memberA
  have ⟨inB, assignedB⟩ := reached.namedSchedule_owner memberB
  exact different (reached.schedule_owner_injective inA inB assignedA (same.symm ▸ assignedB))

/-- One sequential run contains every recorded reply and every committed
write. It invokes each slot at most once and orders nonoverlapping calls.
Only unanswered writes with a committed entry enter the run. -/
structure Linearization (voters : List Peer) (machine : Machine α) (state : State α)
    (calls : List (NamedCall α)) : Prop where
  schedule : calls.map NamedCall.event = state.schedule
  once : (calls.map NamedCall.id).Nodup
  invoked : ∀ call ∈ calls, ∃ invocation, InvokedAt voters machine invocation state call.id call.event.call
  answers : ∀ reply ∈ state.replies, ∃ call ∈ calls, call.id = reply.id ∧ call.event.answer = reply.result
  run : machine.executeAll machine.initial (calls.map (fun call => call.event.call)) =
    ((committedEntries state.app.cluster.commits).foldl machine.apply machine.initial,
      calls.map (fun call => call.event.answer))
  realTime : ∀ {before after firstId secondId left right} (i : left < calls.length) (j : right < calls.length),
    Reached voters machine before → before.step voters machine (.respond firstId) = some after →
    Continues voters machine after state → after.nextId ≤ secondId →
    calls[left].id = firstId → calls[right].id = secondId → left < right

/-- Linearize the fixed voter write and barrier read model, including
crashes and interrupted append writes. -/
theorem Reached.linearizable {voters} {machine : Machine α} {state}
    (reached : Reached voters machine state) : Linearization voters machine state reached.namedSchedule := by
  refine ⟨reached.namedSchedule_events, reached.namedSchedule_nodup, ?_, ?_, ?_, ?_⟩
  · intro call member
    obtain ⟨scheduled, owned⟩ := reached.namedSchedule_owner member
    exact reached.scheduled_invocation scheduled owned
  · intro reply recorded

    -- Start with a reply the caller saw. Find the scheduled call that accounts for both its
    -- ID and its result.
    obtain ⟨event, scheduled, owned, _, answer⟩ := reached.reply_in_schedule recorded
    rw [← reached.namedSchedule_events] at scheduled
    obtain ⟨call, member, rfl⟩ := List.mem_map.mp scheduled
    have ⟨_, named⟩ := reached.namedSchedule_owner member
    obtain ⟨id, _, unique⟩ := reached.schedule_owner (reached.namedSchedule_owner member).1
    exact ⟨call, member, (unique _ named).trans (unique _ owned).symm, answer⟩
  · have run := reached.execute_schedule
    rw [← reached.namedSchedule_events] at run
    simpa only [List.map_map, Function.comp_def] using run
  · intro before after firstId secondId left right i j prior took later unused leftId rightId
    let calls := reached.namedSchedule
    have ⟨inA, assignedA⟩ := reached.namedSchedule_owner (List.getElem_mem (l := calls) i)
    have ⟨inB, assignedB⟩ := reached.namedSchedule_owner (List.getElem_mem (l := calls) j)
    have earlier := scheduled_in_real_time prior took later unused inA inB (leftId ▸ assignedA) (rightId ▸ assignedB)
    have ordered : (reached.namedSchedule.map NamedCall.event).Pairwise (fun a b => a.index ≤ b.index) :=
      reached.namedSchedule_events.symm ▸ schedule_ordered _ _ _
    have sorted := List.pairwise_map.mp ordered
    by_cases inOrder : left < right
    · exact inOrder
    · rcases Nat.eq_or_lt_of_le (Nat.le_of_not_gt inOrder) with same | reversed
      · subst right
        exact False.elim (Nat.lt_irrefl _ earlier)
      · exact False.elim (Nat.not_lt_of_ge (sorted.rel_getElem_of_lt j i reversed) earlier)

end QuorumKit.Raft.History.Client
