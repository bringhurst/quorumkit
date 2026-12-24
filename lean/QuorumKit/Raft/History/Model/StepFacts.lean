import QuorumKit.Raft.History.Model

/-!
# Facts from each cluster step

The executable step reads a queue slot, checks whether a replica is
online, and runs a local transition. The proofs usually need to know
which message was delivered and what ruled the transition. This view
names those facts once so each history proof can focus on its invariant.
-/

namespace QuorumKit.Raft.History

/-- A view of a completed step. For example, a received append names a
message from the old queue and a new disk state obtained from that exact
message. This relation describes what `step` did. Reachability comes
from the executable steps. -/
inductive StepFacts (voters : List Peer) (before : Cluster) : Cluster → Prop where
  | start (peer : Peer) (hard : State) (campaign : Campaign)
      (started : startElection (before.nodes peer).hard (.stable voters) peer maxTerm = some (hard, campaign)) :
      StepFacts voters before (before.start voters peer hard campaign)
  | vote (peer : Peer) (request : VoteRequest) (queued : Message.request peer request ∈ before.network) :
      StepFacts voters before (before.handleRequest peer request)
  | grant (grant : Grant) (campaign : Campaign) (queued : Message.grant grant ∈ before.network)
      (active : (before.nodes grant.candidate).campaign = some campaign)
      (pending : elected (.stable voters) campaign ≠ true) :
      StepFacts voters before (before.countGrant voters grant campaign)
  | propose (peer : Peer) (command : Nat) (next : Node)
      (written : (before.nodes peer).propose voters command = some next) :
      StepFacts voters before (before.recordProposal peer command next)
  | send (sender recipient : Peer) (prev count : Nat) (append : Append) (campaign : Campaign)
      (active : (before.nodes sender).campaign = some campaign)
      (won : elected (.stable voters) campaign = true)
      (made : (before.nodes sender).makeAppend sender recipient prev count = some append) :
      StepFacts voters before { before with network := .append append :: before.network }
  | receive (append : Append) (queued : Message.append append ∈ before.network) :
      StepFacts voters before (before.handleAppend append)
  | matchReply (append : Append) (queued : Message.acknowledged append ∈ before.network)
      (countable : (before.nodes append.sender).canCountAppendReply voters append = true) :
      StepFacts voters before
        (before.update append.sender ((before.nodes append.sender).recordMatch append.recipient append.through))
  | commit (peer : Peer) (index : Nat)
      (planned : (before.nodes peer).planCommit voters peer = some index)
      (advanced : (before.nodes peer).committed < index) :
      StepFacts voters before (before.recordCommit peer index)
  | drop (slot : Nat) : StepFacts voters before { before with network := before.network.eraseIdx slot }
  | crash (peer : Peer) : StepFacts voters before (before.update peer (before.nodes peer).afterCrash)
  | restart (peer : Peer) :
      StepFacts voters before (before.update peer { before.nodes peer with online := true })
  | unchanged : StepFacts voters before before

/-- Read the facts from an executable step. Every queued message below
comes from the slot the caller selected. Offline actions and wrong types
of messages have no successful step to analyze. -/
theorem step_facts {voters before after} {action : Action} (taken : step voters before action = some after) :
    StepFacts voters before after := by
  -- Open each executable step once. Subsequent proofs can use the facts about the affected
  -- node and the messages it queued.
  cases action with
  | timeout peer =>
    simp only [step] at taken
    split at taken
    · contradiction
    · cases started : startElection (before.nodes peer).hard (.stable voters) peer maxTerm with
      | none => simp [started] at taken
      | some pair =>
        obtain ⟨hard, campaign⟩ := pair
        simp [started] at taken
        subst after
        exact .start peer hard campaign started
  | request slot =>
    cases message : before.network[slot]? with
    | none => simp [step, message] at taken
    | some packet =>
      cases packet with
      | grant _ | append _ | acknowledged _ => simp [step, message] at taken
      | request voter request =>
        simp [step, message] at taken
        rw [← taken.2]
        exact .vote voter request (List.mem_of_getElem? message)
  | reply slot =>
    cases message : before.network[slot]? with
    | none => simp [step, message] at taken
    | some packet =>
      cases packet with
      | request _ _ | append _ | acknowledged _ => simp [step, message] at taken
      | grant grant =>
        cases active : (before.nodes grant.candidate).campaign with
        | none => simp [step, message, active] at taken
        | some campaign =>
          by_cases won : elected (.stable voters) campaign = true
          · simp [step, message, active, won] at taken
            rw [← taken.2]
            exact .unchanged
          · simp [step, message, active, won] at taken
            rw [← taken.2]
            exact .grant grant campaign (List.mem_of_getElem? message) active won
  | propose peer command =>
    cases written : (before.nodes peer).propose voters command with
    | none => simp [step, written] at taken
    | some node =>
      simp [step, written] at taken
      rw [← taken.2]
      exact .propose peer command node written
  | sendAppend sender recipient prev count =>
    cases active : (before.nodes sender).campaign with
    | none => simp [step, active] at taken
    | some campaign =>
      by_cases won : elected (.stable voters) campaign = true
      · cases made : (before.nodes sender).makeAppend sender recipient prev count with
        | none => simp [step, active, made] at taken
        | some append =>
          simp [step, active, won, made] at taken
          rw [← taken.2]
          exact .send sender recipient prev count append campaign active won made
      · simp [step, active, won] at taken
  | append slot =>
    cases message : before.network[slot]? with
    | none => simp [step, message] at taken
    | some packet =>
      cases packet with
      | request _ _ | grant _ | acknowledged _ => simp [step, message] at taken
      | append append =>
        simp [step, message] at taken
        rw [← taken.2]
        exact .receive append (List.mem_of_getElem? message)
  | appendReply slot =>
    cases message : before.network[slot]? with
    | none => simp [step, message] at taken
    | some packet =>
      cases packet with
      | request _ _ | grant _ | append _ => simp [step, message] at taken
      | acknowledged append =>
        -- The reply may have outlived the campaign that asked for it. Check whether the
        -- sender can still count it.
        by_cases countable : (before.nodes append.sender).canCountAppendReply voters append = true
        · simp [step, message, countable] at taken
          rw [← taken]
          exact .matchReply append (List.mem_of_getElem? message) countable
        · simp [step, message, countable] at taken
          rw [← taken]
          exact .unchanged
  | advanceCommit peer =>
    cases planned : (before.nodes peer).planCommit voters peer with
    | none => simp [step, planned] at taken
    | some index =>
      by_cases grew : (before.nodes peer).committed < index
      · simp [step, planned, grew] at taken
        rw [← taken.2]
        exact .commit peer index planned grew
      · simp [step, planned, grew] at taken
        rw [← taken.2]
        exact .unchanged
  | drop slot =>
    cases Option.some.inj taken
    exact .drop slot
  | crash peer =>
    cases Option.some.inj taken
    exact .crash peer
  | restart peer =>
    simp only [step] at taken
    split at taken
    · contradiction
    · cases Option.some.inj taken
      exact .restart peer

end QuorumKit.Raft.History
