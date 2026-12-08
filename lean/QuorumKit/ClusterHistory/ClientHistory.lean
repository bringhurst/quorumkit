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

private def Origin (voters : List Peer) (machine : Machine α) (state : State α) (id : Nat) (request : Request) : Prop :=
  match request.phase with
  | .invoked => ∃ invocation, InvokedAt voters machine invocation state id request.operation
  | .submitted write => ∃ invocation, InvokedAt voters machine invocation state id request.operation ∧
      write.entry.command = request.operation.command ∧
      write ∉ invocation.app.cluster.proposals ∧ write ∈ state.app.cluster.proposals
  | .answered => True

private theorem Origin.follow {voters} {machine : Machine α} {before after id request}
    (origin : Origin voters machine before id request) (later : Continues voters machine before after) :
    Origin voters machine after id request := by
  obtain ⟨operation, phase⟩ := request
  cases phase with
  | answered => trivial
  | invoked =>
    obtain ⟨invocation, path⟩ := origin
    exact ⟨invocation, path.follow later⟩
  | submitted write =>
    obtain ⟨invocation, path, command, fresh, wrote⟩ := origin
    exact ⟨invocation, path.follow later, command, fresh, later.cluster_continues.proposal_stays_in_history wrote⟩

private theorem request_origin {voters} {machine : Machine α} {state}
    (reached : Reached voters machine state) : ∀ id request,
    state.requests id = some request → Origin voters machine state id request := by
  induction reached with
  | initial => simp
  | @next before after prior action taken ih =>
    intro id request assigned
    have path : Continues voters machine before after := .next .here action taken
    have slot := request_slot taken id
    cases action with
    | drive forwarded => exact (ih id request (slot.2 ▸ assigned)).follow path
    | invoke operation =>
      by_cases same : id = before.nextId
      · have lookup := slot.2
        rw [ite_eq_left same] at lookup
        cases Option.some.inj (assigned.symm.trans lookup)
        exact ⟨before, prior, same.symm, after, taken, .here⟩
      · have unchanged := slot.2.trans (ite_eq_right same)
        exact (ih id request (unchanged ▸ assigned)).follow path
    | submit written peer =>
      by_cases same : id = written
      · subst id
        obtain ⟨operation, write, invoked, submitted, command, fresh, history⟩ := submission_source prior taken
        cases Option.some.inj (assigned.symm.trans submitted)
        obtain ⟨invocation, began⟩ := ih written ⟨operation, .invoked⟩ invoked
        exact ⟨invocation, began.follow path, command,
          fun old => fresh (began.continues.cluster_continues.proposal_stays_in_history old),
          history.symm ▸ List.mem_cons_self⟩
      · exact (ih id request (slot.2 same ▸ assigned)).follow path
    | respond answered =>
      by_cases same : id = answered
      · have changed := slot.2
        rw [ite_eq_left same] at changed
        obtain ⟨operation, reply⟩ := changed
        cases Option.some.inj (assigned.symm.trans reply)
        trivial
      · have unchanged := slot.2
        rw [ite_eq_right same] at unchanged
        exact (ih id request (unchanged ▸ assigned)).follow path

/-- A response checks the proposal written for a preceding invocation.
The proposal was absent at invocation and is present in the history
when apply through its term and index permits a response. -/
theorem response_origin {voters} {machine : Machine α} {before after id}
    (reached : Reached voters machine before) (taken : before.step voters machine (.respond id) = some after) :
    ∃ invocation operation write entry, InvokedAt voters machine invocation before id operation ∧
      write.entry.command = operation.command ∧
      write ∉ invocation.app.cluster.proposals ∧ write ∈ before.app.cluster.proposals ∧
      (before.app.appliedEntries write.leader)[write.prior.length]? = some entry ∧ entry.term = write.entry.term ∧
      after.replies = before.replyAt machine id operation write :: before.replies := by
  obtain ⟨operation, write, entry, assigned, applied, term, reply⟩ := response_source taken
  obtain ⟨invocation, began, command, fresh, wrote⟩ := request_origin reached id _ assigned
  exact ⟨invocation, operation, write, entry, began, command, fresh, wrote, applied, term, reply⟩

/-- An executable reply step has a commit point in its invocation
interval. A write's command is at its returned index. A read's value is the
machine state at its returned index in that commit. -/
theorem response_commit_point {voters} {machine : Machine α} {before after id}
    (reached : Reached voters machine before) (taken : before.step voters machine (.respond id) = some after) :
    ∃ invocation operation reply left right, InvokedAt voters machine invocation before id operation ∧
      after.replies = reply :: before.replies ∧
      CommitPoint voters invocation.app.cluster left right before.app.cluster reply.index ∧
      match operation with
      | .write value => ((committedEntries right.commits)[reply.index - 1]?).map Entry.command = some (value + 1)
      | .read => reply.result = .value (((committedEntries right.commits).take reply.index).foldl machine.apply machine.initial) := by
  obtain ⟨invocation, operation, write, entry, began, command, fresh, wrote, applied, term, reply⟩ :=
    response_origin reached taken
  have incoming := began.reached.application_reached.cluster_reached
  have path := began.continues.cluster_continues
  have observed := reached.application_reached
  cases operation with
  | write value =>
    obtain ⟨left, right, point, committed⟩ := observed.write_commit_point incoming path write.leader fresh wrote term applied
    refine ⟨invocation, .write value, _, left, right, began, reply, point, ?_⟩
    change ((committedEntries right.commits)[write.prior.length + 1 - 1]?).map Entry.command = some (value + 1)
    simpa [committed, Operation.command] using command
  | read =>
    obtain ⟨left, right, point, result⟩ := observed.observation_commit_point incoming path write.leader machine.initial
      machine.apply fresh wrote term applied
    exact ⟨invocation, .read, _, left, right, began, reply, point, congrArg Result.value result⟩

end QuorumKit.ClusterHistory.Client
