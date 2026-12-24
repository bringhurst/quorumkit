import QuorumKit.Raft.History.Client.Model
import QuorumKit.Raft.History.Commit.CommitPoint

/-!
# From invocation to response

Follow the request slot back to the invocation that created it. A submit
adds a proposal that was absent before the submit and therefore absent at
invocation. A response can use that fact to locate its commit point in the
interval between those two client events.
-/

namespace QuorumKit.Raft.History.Client

inductive Continues (voters : List Peer) (machine : Machine α) (first : State α) : State α → Prop
  | here : Continues voters machine first first
  | next {before after : State α} (prior : Continues voters machine first before) (action : Action)
      (taken : before.step voters machine action = some after) : Continues voters machine first after

theorem Continues.trans {voters} {machine : Machine α} {a b c}
    (first : Continues voters machine a b) (second : Continues voters machine b c) : Continues voters machine a c := by
  induction second with
  | here => exact first
  | next _ action taken ih => exact .next ih action taken

theorem Continues.cluster_continues {voters} {machine : Machine α} {first last}
    (path : Continues voters machine first last) : StorageContinues voters first.app.cluster last.app.cluster := by
  induction path with
  | here => exact .here
  | next _ _ taken ih =>
    rcases step_application taken with same | ⟨_, forwarded⟩
    · exact same.symm ▸ ih
    · exact ih.trans (Application.step_cluster forwarded)

theorem Continues.nextId_le {voters} {machine : Machine α} {first last}
    (path : Continues voters machine first last) : first.nextId ≤ last.nextId := by
  induction path with
  | here => exact Nat.le_refl _
  | next _ action taken ih =>
    have slot := request_slot taken 0
    cases action <;> rw [slot.1] <;> omega

theorem Continues.reached {voters} {machine : Machine α} {first last}
    (path : Continues voters machine first last) (firstReached : Reached voters machine first) :
    Reached voters machine last := by
  induction path with
  | here => exact firstReached
  | next _ action taken ih => exact .next ih action taken

theorem Reached.from_initial {voters} {machine : Machine α} {last} (reached : Reached voters machine last) :
    Continues voters machine {} last := by
  induction reached with
  | initial => exact .here
  | next _ action taken ih => exact .next ih action taken

theorem Reached.request_id_lt {voters} {machine : Machine α} {state}
    (reached : Reached voters machine state) {id request} (assigned : state.requests id = some request) :
    id < state.nextId := by
  induction reached generalizing request with
  | initial => simp at assigned
  | @next before after prior action taken ih =>
    have slot := request_slot taken id
    cases action with
    | drive _ => exact slot.1.symm ▸ ih (slot.2 ▸ assigned)
    | invoke operation =>
      rw [slot.1]
      by_cases same : id = before.nextId
      · omega
      · exact Nat.lt_succ_of_lt (ih (slot.2.trans (ite_eq_right same) ▸ assigned))
    | submit written peer =>
      rw [slot.1]
      by_cases same : id = written
      · subst written
        obtain ⟨_, _, invoked, _, _, _, _⟩ := submission_source prior taken
        exact ih invoked
      · exact ih (slot.2 same ▸ assigned)
    | respond answered =>
      rw [slot.1]
      by_cases same : id = answered
      · subst answered
        obtain ⟨_, _, _, submitted, _, _, _, _⟩ := response_source taken
        exact ih submitted
      · have unchanged := slot.2
        rw [ite_eq_right same] at unchanged
        exact ih (unchanged ▸ assigned)

theorem Reached.next_slot_unused {voters} {machine : Machine α} {state}
    (reached : Reached voters machine state) : state.requests state.nextId = none := by
  cases assigned : state.requests state.nextId with
  | none => rfl
  | some request => exact False.elim (Nat.lt_irrefl _ (reached.request_id_lt assigned))

/-- A used slot cannot be allocated again. An answered slot rejects
another submission and another reply. -/
theorem Reached.answered_stays {voters} {machine : Machine α} {before after id operation write action}
    (reached : Reached voters machine before) (answered : before.requests id = some ⟨operation, .answered write⟩)
    (taken : before.step voters machine action = some after) : after.requests id = some ⟨operation, .answered write⟩ := by
  have slot := request_slot taken id
  cases action with
  | drive _ => exact slot.2.trans answered
  | invoke _ =>
    have different := Nat.ne_of_lt (reached.request_id_lt answered)
    exact slot.2.trans ((ite_eq_right different).trans answered)
  | submit written peer =>
    by_cases same : id = written
    · subst written
      obtain ⟨_, _, invoked, _, _, _, _⟩ := submission_source reached taken
      rw [answered] at invoked
      cases invoked
    · exact (slot.2 same).trans answered
  | respond answeredId =>
    by_cases same : id = answeredId
    · subst answeredId
      obtain ⟨_, _, _, submitted, _, _, _, _⟩ := response_source taken
      rw [answered] at submitted
      cases submitted
    · have unchanged := slot.2
      rw [ite_eq_right same] at unchanged
      exact unchanged.trans answered

/-- `invocation` is the state just before the call. The call creates `id`
and the path ends before the response. -/
structure InvokedAt (voters : List Peer) (machine : Machine α)
    (invocation last : State α) (id : Nat) (operation : Operation) : Prop where
  reached : Reached voters machine invocation
  slot : invocation.nextId = id
  path : ∃ started, invocation.step voters machine (.invoke operation) = some started ∧
    Continues voters machine started last

theorem InvokedAt.continues {voters} {machine : Machine α} {invocation last id operation}
    (known : InvokedAt voters machine invocation last id operation) : Continues voters machine invocation last := by
  obtain ⟨_, started, path⟩ := known.path
  exact (Continues.next .here (.invoke operation) started).trans path

private theorem InvokedAt.follow {voters} {machine : Machine α} {invocation before after id operation}
    (known : InvokedAt voters machine invocation before id operation)
    (later : Continues voters machine before after) : InvokedAt voters machine invocation after id operation := by
  -- Go back to the step that allocated the request ID. Its operation tells us what the
  -- caller asked for.
  obtain ⟨started, invoked, path⟩ := known.path
  exact ⟨known.reached, known.slot, started, invoked, path.trans later⟩

private def Origin (voters : List Peer) (machine : Machine α) (first state : State α)
    (id : Nat) (request : Request) : Prop :=
  match request.phase with
  | .invoked => ∃ invocation, Continues voters machine first invocation ∧
      InvokedAt voters machine invocation state id request.operation
  | .submitted write | .answered write => ∃ invocation, Continues voters machine first invocation ∧
      InvokedAt voters machine invocation state id request.operation ∧
      write.entry.command = request.operation.command ∧
      write ∉ invocation.app.cluster.proposals ∧ write ∈ state.app.cluster.proposals

private theorem Origin.follow {voters} {machine : Machine α} {first before after id request}
    (origin : Origin voters machine first before id request) (later : Continues voters machine before after) :
    Origin voters machine first after id request := by
  obtain ⟨operation, phase⟩ := request
  cases phase with
  | invoked =>
    obtain ⟨invocation, prior, path⟩ := origin
    exact ⟨invocation, prior, path.follow later⟩
  | submitted write | answered write =>
    obtain ⟨invocation, prior, path, command, fresh, wrote⟩ := origin
    exact ⟨invocation, prior, path.follow later, command, fresh, later.cluster_continues.proposal_stays_in_history wrote⟩

private theorem request_origin {voters} {machine : Machine α} {first state}
    (reached : Reached voters machine first) (later : Continues voters machine first state)
    {id : Nat} (freshId : first.nextId ≤ id) : ∀ request,
    state.requests id = some request → Origin voters machine first state id request := by
  induction later with
  | here =>
    intro _ assigned
    exact False.elim (Nat.not_lt_of_ge freshId (reached.request_id_lt assigned))
  | @next before after prior action taken ih =>
    intro request assigned
    have path : Continues voters machine before after := .next .here action taken
    have slot := request_slot taken id
    cases action with
    | drive _ => exact (ih request (slot.2 ▸ assigned)).follow path
    | invoke operation =>
      by_cases same : id = before.nextId
      · have lookup := slot.2
        rw [ite_eq_left same] at lookup
        cases Option.some.inj (assigned.symm.trans lookup)
        exact ⟨before, prior, prior.reached reached, same.symm, after, taken, .here⟩
      · have unchanged := slot.2.trans (ite_eq_right same)
        exact (ih request (unchanged ▸ assigned)).follow path
    | submit written peer =>
      by_cases same : id = written
      · subst written
        obtain ⟨operation, write, invoked, submitted, command, fresh, history⟩ :=
          submission_source (prior.reached reached) taken
        cases Option.some.inj (assigned.symm.trans submitted)
        obtain ⟨invocation, earlier, began⟩ := ih ⟨operation, .invoked⟩ invoked
        exact ⟨invocation, earlier, began.follow path, command,
          fun old => fresh (began.continues.cluster_continues.proposal_stays_in_history old),
          history.symm ▸ List.mem_cons_self⟩
      · exact (ih request (slot.2 same ▸ assigned)).follow path
    | respond answered =>
      by_cases same : id = answered
      · have changed := slot.2
        rw [ite_eq_left same] at changed
        obtain ⟨operation, write, submitted, answered⟩ := changed
        cases Option.some.inj (assigned.symm.trans answered)
        exact (ih ⟨operation, .submitted write⟩ submitted).follow path
      · have unchanged := slot.2
        rw [ite_eq_right same] at unchanged
        exact (ih request (unchanged ▸ assigned)).follow path

/-- Trace a proposal to its invocation from a state where the request
slot was still unused. -/
theorem Reached.proposal_invoked_from {voters} {machine : Machine α} {first last id write}
    (reached : Reached voters machine first) (later : Continues voters machine first last)
    (unallocated : first.nextId ≤ id) (assigned : last.proposalFor id = some write) :
    ∃ invocation request, last.requests id = some request ∧ Continues voters machine first invocation ∧
      InvokedAt voters machine invocation last id request.operation ∧ write.entry.command = request.operation.command ∧
      write ∉ invocation.app.cluster.proposals ∧ write ∈ last.app.cluster.proposals := by
  cases lookup : last.requests id with
  | none => simp [State.proposalFor, lookup] at assigned
  | some request =>
    obtain ⟨operation, phase⟩ := request
    have origin := request_origin reached later unallocated _ lookup
    cases phase with
    | invoked => simp [State.proposalFor, lookup, Phase.proposal] at assigned
    | submitted proposal | answered proposal =>
      simp [State.proposalFor, lookup, Phase.proposal] at assigned
      subst write
      obtain ⟨invocation, earlier, began, command, fresh, member⟩ := origin
      exact ⟨invocation, _, rfl, earlier, began, command, fresh, member⟩

/-- A proposal in a request slot comes from that request's invocation.
The slot still names it after the request answers. -/
theorem Reached.proposal_invoked {voters} {machine : Machine α} {last id write}
    (reached : Reached voters machine last) (assigned : last.proposalFor id = some write) :
    ∃ invocation operation, InvokedAt voters machine invocation last id operation ∧
      write.entry.command = operation.command ∧ write ∉ invocation.app.cluster.proposals := by
  obtain ⟨invocation, request, _, _, began, command, fresh, _⟩ :=
    (Reached.initial : Reached voters machine {}).proposal_invoked_from reached.from_initial (Nat.zero_le id) assigned
  exact ⟨invocation, request.operation, began, command, fresh⟩

/-- A response checks the proposal written for a preceding invocation.
When the request slot was unused at `first`, the invocation occurs on
the way from `first` to the response. -/
theorem response_origin_from {voters} {machine : Machine α} {first before after id}
    (reached : Reached voters machine first) (later : Continues voters machine first before)
    (freshId : first.nextId ≤ id) (taken : before.step voters machine (.respond id) = some after) :
    ∃ invocation operation write entry, Continues voters machine first invocation ∧
      InvokedAt voters machine invocation before id operation ∧ write.entry.command = operation.command ∧
      write ∉ invocation.app.cluster.proposals ∧ write ∈ before.app.cluster.proposals ∧
      (before.app.appliedEntries write.leader)[write.prior.length]? = some entry ∧ entry.term = write.entry.term ∧
      after.replies = before.replyAt machine id operation write :: before.replies := by
  -- Unpack the reply into the proposed entry and the evidence that the replica applied it.
  -- Two requests can carry identical commands.
  obtain ⟨operation, write, entry, assigned, _, applied, term, reply⟩ := response_source taken
  obtain ⟨invocation, earlier, began, command, fresh, wrote⟩ := request_origin reached later freshId _ assigned
  exact ⟨invocation, operation, write, entry, earlier, began, command, fresh, wrote, applied, term, reply⟩

/-- The reply agrees with the sequential application through its index.
A write names its command. A read sees the whole prefix at that index. -/
def Reply.agreesWith (reply : Reply α) (machine : Machine α) (entries : List Entry) (operation : Operation) : Prop :=
  match operation with
  | .write value => reply.result = .written ∧ (entries[reply.index - 1]?).map Entry.command = some (value + 1)
  | .read => reply.result = .value ((entries.take reply.index).foldl machine.apply machine.initial)

/-- A longer committed log gives the same result at the reply's index. -/
theorem Reply.agreesWith_extend {reply : Reply α} {machine : Machine α} {entries extended operation}
    (agrees : reply.agreesWith machine entries operation) (covers : reply.index ≤ entries.length)
    (longer : entries <+: extended) : reply.agreesWith machine extended operation := by
  obtain ⟨suffix, rfl⟩ := longer
  cases operation with
  | write value =>
    have slot : reply.index - 1 < entries.length := by
      have present := agrees.2
      cases found : entries[reply.index - 1]? with
      | none => simp [found] at present
      | some entry => exact (List.getElem?_eq_some_iff.mp found).choose
    exact ⟨agrees.1, by rw [List.getElem?_append_left slot]; exact agrees.2⟩
  | read =>
    unfold agreesWith at agrees ⊢
    rwa [List.take_append_of_le_length covers]

/-- An executable reply step has a commit point in its invocation
interval. A write's command is at its returned index. A read's value is the
machine state at its returned index in that commit. -/
theorem response_commit_point {voters} {machine : Machine α} {first before after id}
    (reached : Reached voters machine first) (later : Continues voters machine first before)
    (freshId : first.nextId ≤ id) (taken : before.step voters machine (.respond id) = some after) :
    ∃ invocation operation reply left right, Continues voters machine first invocation ∧
      InvokedAt voters machine invocation before id operation ∧
      reply.id = id ∧ after.replies = reply :: before.replies ∧
      CommitPoint voters invocation.app.cluster left right before.app.cluster reply.index ∧
      reply.agreesWith machine (committedEntries right.commits) operation := by
  obtain ⟨invocation, operation, write, entry, earlier, began, command, fresh, wrote, applied, term, reply⟩ :=
    response_origin_from reached later freshId taken
  have incoming := began.reached.application_reached.cluster_reached
  have path := began.continues.cluster_continues
  have observed := (later.reached reached).application_reached
  cases operation with
  | write value =>
    obtain ⟨left, right, point, committed⟩ := observed.write_commit_point incoming path write.leader fresh wrote term applied
    refine ⟨invocation, .write value, _, left, right, earlier, began, rfl, reply, point, rfl, ?_⟩
    change ((committedEntries right.commits)[write.prior.length + 1 - 1]?).map Entry.command = some (value + 1)
    simpa [committed, Operation.command] using command
  | read =>
    obtain ⟨left, right, point, result⟩ := observed.observation_commit_point incoming path write.leader machine.initial
      machine.apply fresh wrote term applied
    exact ⟨invocation, .read, _, left, right, earlier, began, rfl, reply, point, congrArg Result.value result⟩

/-- A reply's index falls between the committed lengths at invocation
and response. The lower bound also holds at any earlier state in the
same history where the request slot has not been allocated. -/
theorem response_index {voters} {machine : Machine α} {first before after id}
    (reached : Reached voters machine first) (later : Continues voters machine first before)
    (freshId : first.nextId ≤ id) (taken : before.step voters machine (.respond id) = some after) :
    ∃ reply, after.replies = reply :: before.replies ∧
      (committedEntries first.app.cluster.commits).length < reply.index ∧
      reply.index ≤ (committedEntries after.app.cluster.commits).length := by
  obtain ⟨invocation, _, reply, _, _, earlier, began, _, added, point, _⟩ := response_commit_point reached later freshId taken
  have atFirst := reached.application_reached.cluster_reached
  have toCommit := earlier.cluster_continues.trans point.incoming
  have low := (toCommit.committed_entries_grow atFirst).length_le
  have high := (point.entries_prefix began.reached.application_reached.cluster_reached).length_le
  refine ⟨reply, added, Nat.lt_of_le_of_lt low point.pending, ?_⟩
  rw [response_keeps_application taken]
  exact Nat.le_trans point.covered high

/-- If the first response precedes the second invocation, their indexes
are strictly ordered. This holds for both reply kinds and across restart. -/
theorem responses_in_real_time {voters} {machine : Machine α} {a b c d call firstId secondId operation}
    (first : Reached voters machine a) (answer : a.step voters machine (.respond firstId) = some b)
    (between : Continues voters machine b call) (invoked : InvokedAt voters machine call c secondId operation)
    (nextAnswer : c.step voters machine (.respond secondId) = some d) :
    ∃ left right, b.replies = left :: a.replies ∧ d.replies = right :: c.replies ∧ left.index < right.index := by
  obtain ⟨left, firstReply, _, covered⟩ := response_index .initial first.from_initial (Nat.zero_le firstId) answer

  -- At the first reply the second call has no slot yet. The allocation counter lets us
  -- carry that fact forward.
  have unallocated := invoked.slot ▸ between.nextId_le
  obtain ⟨right, secondReply, past, _⟩ := response_index (.next first _ answer)
    (between.trans invoked.continues) unallocated nextAnswer
  exact ⟨left, right, firstReply, secondReply, Nat.lt_of_le_of_lt covered past⟩

/-- The response's call and reply are both on a path to the final state.
Its meaning is unchanged when later commits extend the log. -/
def Completed (voters : List Peer) (machine : Machine α) (last : State α)
    (operation : Operation) (reply : Reply α) : Prop :=
  (0 < reply.index ∧ reply.index ≤ (committedEntries last.app.cluster.commits).length) ∧
  reply.agreesWith machine (committedEntries last.app.cluster.commits) operation ∧
  ∃ invocation before after, InvokedAt voters machine invocation before reply.id operation ∧
    before.step voters machine (.respond reply.id) = some after ∧
    after.replies = reply :: before.replies ∧ Continues voters machine after last

private theorem Completed.follow {voters} {machine : Machine α} {first last operation reply}
    (answered : Completed voters machine first operation reply) (firstReached : Reached voters machine first)
    (later : Continues voters machine first last) : Completed voters machine last operation reply := by
  obtain ⟨⟨positive, covered⟩, agrees, call, before, after, began, taken, added, path⟩ := answered
  have grows := later.cluster_continues.committed_entries_grow firstReached.application_reached.cluster_reached
  exact ⟨⟨positive, Nat.le_trans covered grows.length_le⟩, Reply.agreesWith_extend agrees covered grows,
    call, before, after, began, taken, added, path.trans later⟩

private theorem response_completed {voters} {machine : Machine α} {before after : State α} {id}
    (reached : Reached voters machine before) (taken : before.step voters machine (.respond id) = some after) :
    ∃ operation reply, after.replies = reply :: before.replies ∧ Completed voters machine after operation reply := by
  obtain ⟨call, operation, reply, left, right, _, began, slot, added, point, agrees⟩ :=
    response_commit_point .initial reached.from_initial (Nat.zero_le id) taken
  have grows := point.entries_prefix began.reached.application_reached.cluster_reached
  rw [← response_keeps_application taken] at grows
  refine ⟨operation, reply, added, ⟨Nat.zero_lt_of_lt point.pending, Nat.le_trans point.covered grows.length_le⟩,
    Reply.agreesWith_extend agrees point.covered grows, call, before, after, ?_, ?_, added, .here⟩
  · rwa [slot]
  · rwa [slot]

/-- Every reply in a client history matches the final commit sequence.
This includes replies given before a crash or an interrupted append. -/
theorem Reached.completed_replies {voters} {machine : Machine α} {last}
    (reached : Reached voters machine last) {reply} (member : reply ∈ last.replies) :
    ∃ operation, Completed voters machine last operation reply := by
  induction reached with
  | initial => simp at member
  | @next before after prior action taken ih =>
    have later : Continues voters machine before after := .next .here action taken
    have previous (old : reply ∈ before.replies) : ∃ operation, Completed voters machine after operation reply := by
      obtain ⟨operation, completed⟩ := ih old
      exact ⟨operation, completed.follow prior later⟩
    have same := step_replies taken
    cases action with
    | drive _ | invoke _ | submit _ _ => exact previous (same ▸ member)
    | respond id =>
      obtain ⟨operation, newReply, added, completed⟩ := response_completed prior taken
      rw [added, List.mem_cons] at member
      rcases member with rfl | earlier
      · exact ⟨operation, completed⟩
      · exact previous earlier

end QuorumKit.Raft.History.Client
