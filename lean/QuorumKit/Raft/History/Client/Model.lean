import QuorumKit.Raft.History.Application.StateMachineSafety

/-!
# Clients that wait for apply

A write proposes a command. A read proposes a no-op and waits for it to
apply before observing application state. The caller chooses when to start
or submit a request, when to drive Raft, and when to consume a response.
Commands can repeat. Each submission records the term and index of its
own entry so an older or overwritten entry cannot finish the request.

This model allows one submission per invocation. A submitted request may
never finish, including after leader loss. It uses the fixed voter
application model with no snapshots or external effects.
-/

namespace QuorumKit.Raft.History.Client

inductive Operation where
  | write (value : Nat)
  | read
  deriving DecidableEq

/-- Reserve zero for no-ops. A write of zero still changes the machine. -/
def Operation.command : Operation → Nat
  | .write value => value + 1
  | .read => 0

structure Machine (α : Type) where
  initial : α
  write : α → Nat → α

def Machine.apply (machine : Machine α) (value : α) (entry : Entry) : α :=
  -- Zero encodes a barrier. A command uses its number plus one, so command zero still has a
  -- distinct encoding.
  match entry.command with
  | 0 => value
  | command + 1 => machine.write value command

inductive Phase where
  | invoked
  | submitted (write : Proposal)
  | answered (write : Proposal)

def Phase.proposal : Phase → Option Proposal
  | .invoked => none
  | .submitted write | .answered write => some write

structure Request where
  operation : Operation
  phase : Phase := .invoked

inductive Result (α : Type) where
  | written
  | value (result : α)
  deriving DecidableEq

/-- A write responds for its own index. A read can include commands that
applied after its no-op. Save the observed index alongside the value. -/
structure Reply (α : Type) where
  id : Nat
  index : Nat
  result : Result α
  deriving DecidableEq

structure State (α : Type) where
  app : Application := {}
  nextId : Nat := 0
  requests : Nat → Option Request := fun _ => none
  replies : List (Reply α) := []

def State.proposalFor (state : State α) (id : Nat) : Option Proposal :=
  (state.requests id).bind fun request => request.phase.proposal

inductive Action where
  | drive (action : Application.Action)
  | invoke (operation : Operation)
  | submit (id : Nat) (peer : Peer)
  | respond (id : Nat)

private def State.setRequest (state : State α) (id : Nat) (request : Request) : State α :=
  { state with requests := fun other => if other = id then some request else state.requests other }

private def driveAllowed : Application.Action → Bool
  | .raft (.propose _ _) => false
  | _ => true

private def readReady (voters : List Peer) (node : Node) (term : UInt64) : Bool :=
  node.hard.term == term && node.campaign.any (elected (.stable voters))

def State.replyAt (state : State α) (machine : Machine α) (id : Nat)
    (operation : Operation) (proposal : Proposal) : Reply α :=
  match operation with
  | .write _ => ⟨id, proposal.prior.length + 1, .written⟩
  | .read =>
    let peer := proposal.leader
    ⟨id, state.app.applied peer, .value (state.app.machineState peer machine.initial machine.apply)⟩

private def canObserve (voters : List Peer) (node : Node) (operation : Operation)
    (expected actual : UInt64) : Bool :=
  let serving := if operation = .read then readReady voters node expected else true
  node.online && actual == expected && serving

private def State.observe (voters : List Peer) (machine : Machine α) (state : State α)
    (id : Nat) (operation : Operation) (proposal : Proposal) : Option (Reply α) := do
  let peer := proposal.leader
  let node := state.app.cluster.nodes peer
  let entry ← (state.app.appliedEntries peer)[proposal.prior.length]?
  if canObserve voters node operation proposal.entry.term entry.term then
    some (state.replyAt machine id operation proposal)
  else none

def State.step (voters : List Peer) (machine : Machine α) (state : State α) : Action → Option (State α)
  | .drive action =>
    if driveAllowed action then do
      let app ← state.app.step voters action
      some { state with app }
    else none
  | .invoke operation =>
    some { state.setRequest state.nextId { operation } with nextId := state.nextId + 1 }
  | .submit id peer => do
    let ⟨operation, .invoked⟩ ← state.requests id | none
    let app ← state.app.step voters (.raft (.propose peer operation.command))
    let proposal ← app.cluster.proposals.head?
    some { state.setRequest id ⟨operation, .submitted proposal⟩ with app }
  | .respond id => do
    let ⟨operation, .submitted proposal⟩ ← state.requests id | none
    let reply ← state.observe voters machine id operation proposal
    some { state.setRequest id ⟨operation, .answered proposal⟩ with replies := reply :: state.replies }

inductive Reached (voters : List Peer) (machine : Machine α) : State α → Prop
  | initial : Reached voters machine {}
  | next {before after : State α} (prior : Reached voters machine before) (action : Action)
      (taken : before.step voters machine action = some after) : Reached voters machine after

private theorem submit_step {voters} {machine : Machine α} {before after id peer}
    (taken : State.step voters machine before (.submit id peer) = some after) :
    ∃ operation proposal, before.requests id = some ⟨operation, .invoked⟩ ∧
      before.app.step voters (.raft (.propose peer operation.command)) = some after.app ∧
      after.app.cluster.proposals.head? = some proposal ∧
      after.requests id = some ⟨operation, .submitted proposal⟩ ∧
      after.nextId = before.nextId ∧ after.replies = before.replies ∧
      ∀ other, other ≠ id → after.requests other = before.requests other := by
  simp only [State.step] at taken
  cases lookedUp : before.requests id with
  | none => simp [lookedUp] at taken
  | some request =>
    obtain ⟨operation, phase⟩ := request
    cases phase with
    | submitted _ | answered _ => simp [lookedUp] at taken
    | invoked =>
      cases proposed : before.app.step voters (.raft (.propose peer operation.command)) with
      | none => simp [lookedUp, proposed] at taken
      | some app =>
        cases stored : app.cluster.proposals.head? with
        | none => simp [lookedUp, proposed, stored] at taken
        | some write =>
          simp [lookedUp, proposed, stored] at taken
          subst after
          refine ⟨operation, write, rfl, proposed, stored, by simp [State.setRequest], rfl, rfl, ?_⟩
          intro other different
          simp [State.setRequest, different]

private theorem respond_step {voters} {machine : Machine α} {before after id}
    (taken : State.step voters machine before (.respond id) = some after) :
    ∃ operation proposal reply, before.requests id = some ⟨operation, .submitted proposal⟩ ∧
      before.observe voters machine id operation proposal = some reply ∧
      after = { before.setRequest id ⟨operation, .answered proposal⟩ with replies := reply :: before.replies } := by
  simp only [State.step] at taken
  cases lookedUp : before.requests id with
  | none => simp [lookedUp] at taken
  | some request =>
    obtain ⟨operation, phase⟩ := request
    cases phase with
    | invoked | answered _ => simp [lookedUp] at taken
    | submitted proposal =>
      cases observed : before.observe voters machine id operation proposal with
      | none => simp [lookedUp, observed] at taken
      | some reply =>
        simp [lookedUp, observed] at taken
        exact ⟨operation, proposal, reply, rfl, observed, taken.symm⟩

theorem response_keeps_application {voters} {machine : Machine α} {before after id}
    (taken : State.step voters machine before (.respond id) = some after) : after.app = before.app := by
  obtain ⟨_, _, _, _, _, rfl⟩ := respond_step taken
  rfl

/-- A response comes from the entry checked by its submission. The read
value comes from the applied prefix at the response step. -/
theorem response_source {voters} {machine : Machine α} {before after id}
    (taken : State.step voters machine before (.respond id) = some after) :
    ∃ operation proposal entry, before.requests id = some ⟨operation, .submitted proposal⟩ ∧
      after.requests id = some ⟨operation, .answered proposal⟩ ∧
      (before.app.appliedEntries proposal.leader)[proposal.prior.length]? = some entry ∧
      entry.term = proposal.entry.term ∧
      after.replies = before.replyAt machine id operation proposal :: before.replies := by
  obtain ⟨operation, proposal, reply, request, observed, rfl⟩ := respond_step taken
  cases present : (before.app.appliedEntries proposal.leader)[proposal.prior.length]? with
  | none => simp [State.observe, present] at observed
  | some entry =>
    by_cases ready : canObserve voters (before.app.cluster.nodes proposal.leader) operation
        proposal.entry.term entry.term = true
    · simp [State.observe, present, ready] at observed
      have term := (Bool.and_eq_true_iff.mp (Bool.and_eq_true_iff.mp ready).1).2
      subst reply
      exact ⟨operation, proposal, entry, request, by simp [State.setRequest], present, beq_iff_eq.mp term, rfl⟩
    · simp [State.observe, present, ready] at observed

/-- Project a client step to the same application state or one application step. -/
theorem step_application {voters} {machine : Machine α} {before after action}
    (taken : State.step voters machine before action = some after) :
    after.app = before.app ∨ ∃ action, before.app.step voters action = some after.app := by
  cases action with
  | drive action =>
    by_cases allowed : driveAllowed action = true
    · cases stepped : before.app.step voters action with
      | none => simp [State.step, allowed, stepped] at taken
      | some app =>
        simp [State.step, allowed, stepped] at taken
        subst after
        exact Or.inr ⟨action, stepped⟩
    · simp [State.step, allowed] at taken
  | invoke operation =>
    simp [State.step] at taken
    subst after
    exact Or.inl rfl
  | submit id peer =>
    obtain ⟨_, _, _, proposed, _, _, _, _, _⟩ := submit_step taken
    exact Or.inr ⟨_, proposed⟩
  | respond id =>
    obtain ⟨_, _, _, _, _, rfl⟩ := respond_step taken
    exact Or.inl rfl

/-- The client model uses the application's existing consensus and apply
steps. Invocations and responses do not change those states. -/
theorem Reached.application_reached {voters} {machine : Machine α} {state : State α}
    (reached : Reached voters machine state) : Application.Reached voters state.app := by
  induction reached with
  | initial => exact .initial
  | next prior action taken ih =>
    rcases step_application taken with same | ⟨forwarded, stepped⟩
    · exact same.symm ▸ ih
    · exact .next ih forwarded stepped

/-- A submit names the new proposal it wrote for this request. It cannot
pick a previously submitted entry, even when the payloads repeat. -/
theorem submission_source {voters} {machine : Machine α} {before after id peer}
    (reached : Reached voters machine before) (taken : State.step voters machine before (.submit id peer) = some after) :
    ∃ operation proposal, before.requests id = some ⟨operation, .invoked⟩ ∧
      after.requests id = some ⟨operation, .submitted proposal⟩ ∧
      proposal.entry.command = operation.command ∧ proposal ∉ before.app.cluster.proposals ∧
      after.app.cluster.proposals = proposal :: before.app.cluster.proposals := by
  obtain ⟨operation, proposal, invoked, proposed, head, submitted, _, _, _⟩ := submit_step taken
  have raft := (Application.raft_step proposed).1

  -- Inspect the replica that took the order. Its log just before the write tells us the
  -- position of the new proposal.
  let cluster := before.app.cluster
  let node := cluster.nodes peer
  cases wrote : (before.app.cluster.nodes peer).propose voters operation.command with
  | none => simp [History.step, wrote] at raft
  | some changed =>
    simp [History.step, wrote] at raft
    have same : after.app.cluster = cluster.recordProposal peer operation.command changed := raft.2.symm
    have exactProposal : ({ leader := peer, prior := node.entries, entry := ⟨node.hard.term, operation.command⟩ } : Proposal) =
        proposal := by simpa [same, Cluster.recordProposal, node] using head
    refine ⟨operation, proposal, invoked, submitted, ?_, ?_, ?_⟩
    · rw [← exactProposal]
    · rw [← exactProposal]
      intro old
      have active : node.campaign.isSome = true := by
        change node.propose voters operation.command = some changed at wrote
        cases campaign : node.campaign with
        | none => simp [Node.propose, campaign] at wrote
        | some _ => rfl
      have covered := reached.application_reached.cluster_reached.proposal_prefix_at_live_campaign
        _ old rfl active
      have length := covered.length_le
      simp [node, cluster] at length
      omega
    · rw [same, ← exactProposal]
      rfl

/-- Describe the request slot after a step. A call to Raft does not
change the slots. Every client action changes just one slot. -/
theorem request_slot {voters} {machine : Machine α} {before after action}
    (taken : State.step voters machine before action = some after) (id : Nat) :
    match action with
    | .drive _ => after.nextId = before.nextId ∧ after.requests id = before.requests id
    | .invoke operation =>
      after.nextId = before.nextId + 1 ∧
        after.requests id = (if id = before.nextId then some ⟨operation, .invoked⟩ else before.requests id)
    | .submit written _ => after.nextId = before.nextId ∧ (id ≠ written → after.requests id = before.requests id)
    | .respond answered =>
      after.nextId = before.nextId ∧
        (if id = answered then ∃ operation write,
          before.requests id = some ⟨operation, .submitted write⟩ ∧
          after.requests id = some ⟨operation, .answered write⟩
         else after.requests id = before.requests id) := by
  cases action with
  | drive action =>
    by_cases allowed : driveAllowed action = true
    · cases stepped : before.app.step voters action with
      | none => simp [State.step, allowed, stepped] at taken
      | some app =>
        simp [State.step, allowed, stepped] at taken
        subst after
        exact ⟨rfl, rfl⟩
    · simp [State.step, allowed] at taken
  | invoke operation =>
    simp [State.step] at taken
    subst after
    exact ⟨rfl, rfl⟩
  | submit written peer =>
    obtain ⟨_, _, _, _, _, _, counter, _, others⟩ := submit_step taken
    exact ⟨counter, others id⟩
  | respond answered =>
    obtain ⟨operation, proposal, _, request, _, rfl⟩ := respond_step taken
    refine ⟨rfl, ?_⟩
    by_cases same : id = answered
    · subst id
      exact ite_eq_left rfl ▸ ⟨operation, proposal, request, by simp [State.setRequest]⟩
    · simp [State.setRequest, same]

/-- Only a response can add a reply. -/
theorem step_replies {voters} {machine : Machine α} {before after action}
    (taken : State.step voters machine before action = some after) :
    match action with
    | .respond id => ∃ reply, reply.id = id ∧ after.replies = reply :: before.replies
    | _ => after.replies = before.replies := by
  cases action with
  | drive action =>
    by_cases allowed : driveAllowed action = true
    · cases stepped : before.app.step voters action with
      | none => simp [State.step, allowed, stepped] at taken
      | some app =>
        simp [State.step, allowed, stepped] at taken
        subst after
        rfl
    · simp [State.step, allowed] at taken
  | invoke operation =>
    simp [State.step] at taken
    subst after
    rfl
  | submit id peer =>
    obtain ⟨_, _, _, _, _, _, _, replies, _⟩ := submit_step taken
    exact replies
  | respond id =>
    -- A new reply comes with a request and its proposal. Keep that link even after the
    -- caller has its answer.
    obtain ⟨operation, proposal, _, _, _, _, _, added⟩ := response_source taken
    exact ⟨before.replyAt machine id operation proposal, by cases operation <;> rfl, added⟩

private theorem nonproposal_keeps_proposals {voters before after action}
    (taken : History.step voters before action = some after)
    (excluded : ∀ peer command, action ≠ .propose peer command) : after.proposals = before.proposals := by
  cases action with
  | propose peer command => exact False.elim (excluded peer command rfl)
  | _ =>
    simp only [History.step] at taken
    repeat' first
      | solve | contradiction | rfl
      | exact False.elim (Option.noConfusion taken)
      | rw [Option.bind_eq_bind, Option.bind_eq_some_iff] at taken
        obtain ⟨_, _, taken⟩ := taken
      | split at taken
      | have same := Option.some.inj taken
        subst after
        clear taken
    all_goals unfold Cluster.handleRequest
    all_goals dsimp only
    all_goals split <;> rfl

private theorem driven_proposals {voters before after action}
    (allowed : driveAllowed action = true) (taken : Application.step voters before action = some after) :
    after.cluster.proposals = before.cluster.proposals := by
  cases action with
  | raft raft =>
    refine nonproposal_keeps_proposals (Application.raft_step taken).1 ?_
    intro peer command same
    subst raft
    simp [driveAllowed] at allowed
  | appendFailure slot disk =>
    obtain ⟨_, _, _, _, _, same⟩ := failAppend_result (Application.failed_append_step taken).1
    rw [same]
    rfl
  | apply peer =>
    obtain ⟨_, _, _, rfl⟩ := Application.apply_source taken
    rfl

/-- A proposal can enter the history only through a client submission. -/
theorem step_proposals {voters} {machine : Machine α} {before after action}
    (taken : State.step voters machine before action = some after) :
    match action with
    | .submit _ _ => True
    | _ => after.app.cluster.proposals = before.app.cluster.proposals := by
  cases action with
  | drive action =>
    by_cases allowed : driveAllowed action = true
    · cases stepped : before.app.step voters action with
      | none => simp [State.step, allowed, stepped] at taken
      | some app =>
        simp [State.step, allowed, stepped] at taken
        subst after
        exact driven_proposals allowed stepped
    · simp [State.step, allowed] at taken
  | invoke operation =>
    simp [State.step] at taken
    subst after
    rfl
  | submit _ _ => trivial
  | respond id => rw [response_keeps_application taken]

end QuorumKit.Raft.History.Client
