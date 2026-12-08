import QuorumKit.ClusterHistory.Client
import QuorumKit.ClusterHistory.CommitPoint

/-!
# From invocation to response

Follow the request slot back to the invocation that created it. A submit
adds a proposal that was absent before the submit and therefore absent at
invocation. A response can use that fact to locate its commit point in the
interval between those two client events.
-/

namespace QuorumKit.ClusterHistory.Client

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

private theorem Reached.request_id_lt {voters} {machine : Machine α} {state}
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
        obtain ⟨_, _, _, submitted, _, _, _⟩ := response_source taken
        exact ih submitted
      · have unchanged := slot.2
        rw [ite_eq_right same] at unchanged
        exact ih (unchanged ▸ assigned)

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
  obtain ⟨started, invoked, path⟩ := known.path
  exact ⟨known.reached, known.slot, started, invoked, path.trans later⟩

private def Origin (voters : List Peer) (machine : Machine α) (first state : State α)
    (id : Nat) (request : Request) : Prop :=
  match request.phase with
  | .invoked => ∃ invocation, Continues voters machine first invocation ∧
      InvokedAt voters machine invocation state id request.operation
  | .submitted write => ∃ invocation, Continues voters machine first invocation ∧
      InvokedAt voters machine invocation state id request.operation ∧
      write.entry.command = request.operation.command ∧
      write ∉ invocation.app.cluster.proposals ∧ write ∈ state.app.cluster.proposals
  | .answered => True

private theorem Origin.follow {voters} {machine : Machine α} {first before after id request}
    (origin : Origin voters machine first before id request) (later : Continues voters machine before after) :
    Origin voters machine first after id request := by
  obtain ⟨operation, phase⟩ := request
  cases phase with
  | answered => trivial
  | invoked =>
    obtain ⟨invocation, prior, path⟩ := origin
    exact ⟨invocation, prior, path.follow later⟩
  | submitted write =>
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
        obtain ⟨operation, reply⟩ := changed
        cases Option.some.inj (assigned.symm.trans reply)
        trivial
      · have unchanged := slot.2
        rw [ite_eq_right same] at unchanged
        exact (ih request (unchanged ▸ assigned)).follow path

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
  obtain ⟨operation, write, entry, assigned, applied, term, reply⟩ := response_source taken
  obtain ⟨invocation, earlier, began, command, fresh, wrote⟩ := request_origin reached later freshId _ assigned
  exact ⟨invocation, operation, write, entry, earlier, began, command, fresh, wrote, applied, term, reply⟩

/-- An executable reply step has a commit point in its invocation
interval. A write's command is at its returned index. A read's value is the
machine state at its returned index in that commit. -/
theorem response_commit_point {voters} {machine : Machine α} {first before after id}
    (reached : Reached voters machine first) (later : Continues voters machine first before)
    (freshId : first.nextId ≤ id) (taken : before.step voters machine (.respond id) = some after) :
    ∃ invocation operation reply left right, Continues voters machine first invocation ∧
      InvokedAt voters machine invocation before id operation ∧
      after.replies = reply :: before.replies ∧
      CommitPoint voters invocation.app.cluster left right before.app.cluster reply.index ∧
      match operation with
      | .write value => ((committedEntries right.commits)[reply.index - 1]?).map Entry.command = some (value + 1)
      | .read => reply.result = .value (((committedEntries right.commits).take reply.index).foldl machine.apply machine.initial) := by
  obtain ⟨invocation, operation, write, entry, earlier, began, command, fresh, wrote, applied, term, reply⟩ :=
    response_origin_from reached later freshId taken
  have incoming := began.reached.application_reached.cluster_reached
  have path := began.continues.cluster_continues
  have observed := (later.reached reached).application_reached
  cases operation with
  | write value =>
    obtain ⟨left, right, point, committed⟩ := observed.write_commit_point incoming path write.leader fresh wrote term applied
    refine ⟨invocation, .write value, _, left, right, earlier, began, reply, point, ?_⟩
    change ((committedEntries right.commits)[write.prior.length + 1 - 1]?).map Entry.command = some (value + 1)
    simpa [committed, Operation.command] using command
  | read =>
    obtain ⟨left, right, point, result⟩ := observed.observation_commit_point incoming path write.leader machine.initial
      machine.apply fresh wrote term applied
    exact ⟨invocation, .read, _, left, right, earlier, began, reply, point, congrArg Result.value result⟩

/-- A reply's index falls between the committed lengths at invocation
and response. The lower bound also holds at any earlier state in the
same history where the request slot has not been allocated. -/
theorem response_index {voters} {machine : Machine α} {first before after id}
    (reached : Reached voters machine first) (later : Continues voters machine first before)
    (freshId : first.nextId ≤ id) (taken : before.step voters machine (.respond id) = some after) :
    ∃ reply, after.replies = reply :: before.replies ∧
      (committedEntries first.app.cluster.commits).length < reply.index ∧
      reply.index ≤ (committedEntries after.app.cluster.commits).length := by
  obtain ⟨invocation, _, reply, _, _, earlier, began, added, point, _⟩ := response_commit_point reached later freshId taken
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
  have unallocated := invoked.slot ▸ between.nextId_le
  obtain ⟨right, secondReply, past, _⟩ := response_index (.next first _ answer)
    (between.trans invoked.continues) unallocated nextAnswer
  exact ⟨left, right, firstReply, secondReply, Nat.lt_of_le_of_lt covered past⟩

end QuorumKit.ClusterHistory.Client
