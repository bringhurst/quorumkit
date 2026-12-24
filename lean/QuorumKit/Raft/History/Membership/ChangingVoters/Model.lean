import QuorumKit.Raft.History.Membership.ChangingVoters.Ballots

/-!
# A cluster with changing voters

A replica starts a ballot with the last configuration on its own disk.
A winning ballot keeps those voters. The leader uses the latest log
configuration for commit, including a change it has written and not
committed yet. To write the next configuration it first drains the log.

This history shares the fixed-voter model's log, message and disk
transitions. It uses the replica core for local authority. The caller
chooses times and delivery order. It does not model snapshots or leases.
Commands are names that the caller decodes the same way on every node.
-/

namespace QuorumKit.Raft.History.Changing

def Run.writeLocal (run : Run) (peer : Peer) (command : Nat) (next : ReplicaState) : Run :=
  let node := run.cluster.nodes peer
  let entries := node.entries ++ [⟨node.hard.term, command⟩]
  { run with cluster := run.cluster.recordProposal peer command { node with hard := next.hard, entries } }

def Run.admitProposal (run : Run) (rules : Rules) (peer : Peer) (command : Nat) : Option Unit := do
  let node := run.cluster.nodes peer
  if !node.online then none else
    match rules.decode command with
    | .voters _ => none
    | .barrier => pure ()
    | .data =>
      let current ← activeMembership (run.replica rules peer)
      match current.configuration with
      | .joint .. => none
      | .stable _ => if current.index ≤ node.committed then pure () else none

theorem Run.admitted_proposal_is_not_configuration {run : Run} {rules : Rules} {peer command result}
    (admitted : run.admitProposal rules peer command = some result) :
    (rules.decode command).configuration = none := by
  cases online : (run.cluster.nodes peer).online <;>
    cases decoded : rules.decode command <;> simp [Run.admitProposal, online, decoded, Command.configuration] at admitted ⊢

def Run.propose (run : Run) (rules : Rules) (peer : Peer) (command : Nat) : Option Run := do
  run.admitProposal rules peer command
  let next ← appendLocal (run.replica rules peer) maxTerm
  some (run.writeLocal peer command next)

private theorem Run.writeLocal_keeps_ledger (run : Run) (peer : Peer) (command : Nat) (next : ReplicaState)
    (ledger : GrantHistory.Ledger run.cluster) (term : next.hard.term = (run.cluster.nodes peer).hard.term)
    (vote : next.hard.votedFor = (run.cluster.nodes peer).hard.votedFor) :
    GrantHistory.Ledger (run.writeLocal peer command next).cluster := by
  let node := run.cluster.nodes peer

  -- A local write consumes one log position. It leaves the choice on the ballot alone.
  let written : Node := { node with hard := next.hard, entries := node.entries ++ [⟨node.hard.term, command⟩] }
  have updated := ledger.update_without_vote (peer := peer) (node := written) term vote (fun _ same => same)
  exact updated.same_state rfl rfl rfl

private theorem Run.propose_keeps_ledger {run after : Run} {rules : Rules} {peer : Peer} {command : Nat}
    (ledger : GrantHistory.Ledger run.cluster) (taken : run.propose rules peer command = some after) :
    GrantHistory.Ledger after.cluster := by
  cases admitted : run.admitProposal rules peer command with
  | none => simp [Run.propose, admitted] at taken
  | some _ =>
    cases assigned : appendLocal (run.replica rules peer) maxTerm with
    | none => simp [Run.propose, admitted, assigned] at taken
    | some next =>
      simp [Run.propose, admitted, assigned] at taken
      subst after
      obtain ⟨_, _, term, vote, _⟩ := appendLocal_extends _ _ _ assigned
      exact run.writeLocal_keeps_ledger peer command next ledger
        (by simpa only [Run.replica_hard] using term) (by simpa only [Run.replica_hard] using vote)

private def Run.canConfigure (run : Run) (rules : Rules) (peer : Peer) (change : MembershipChange) : Bool :=
  let node := run.cluster.nodes peer
  node.online && match change with
  | .finish => true
  | .start voters =>
    -- The current tip is the learner barrier. Index zero does not
    -- certify that a learner has replied in this term.
    let scores := fun voter => if node.matchIndex voter = 0 then none else some (node.matchIndex voter)
    membershipCaughtUp (run.replica rules peer) voters scores

def Run.planConfiguration (run : Run) (rules : Rules) (peer : Peer) (command : Nat)
    (change : MembershipChange) : Option ReplicaState := do
  if !run.canConfigure rules peer change then none else do
    let next ← appendMembership (run.replica rules peer) (UInt64.ofNat (run.cluster.nodes peer).committed) maxTerm change
    let expected ← activeMembership next
    if (rules.decode command).configuration = some expected.configuration then some next else none

theorem Run.configurationPlan {run : Run} {rules : Rules} {peer : Peer} {command : Nat}
    {change : MembershipChange} {next : ReplicaState}
    (planned : run.planConfiguration rules peer command change = some next) :
    appendMembership (run.replica rules peer) (UInt64.ofNat (run.cluster.nodes peer).committed) maxTerm change =
      some next ∧ ∃ membership, activeMembership next = some membership ∧
        (rules.decode command).configuration = some membership.configuration := by
  cases ready : run.canConfigure rules peer change with
  | false => simp [Run.planConfiguration, ready] at planned
  | true =>
    cases assigned : appendMembership (run.replica rules peer)
        (UInt64.ofNat (run.cluster.nodes peer).committed) maxTerm change with
    | none => simp [Run.planConfiguration, ready, assigned] at planned
    | some replica =>
      cases current : activeMembership replica with
      | none => simp [Run.planConfiguration, ready, assigned, current] at planned
      | some membership =>
        by_cases decoded : (rules.decode command).configuration = some membership.configuration
        · simp [Run.planConfiguration, ready, assigned, current, decoded] at planned
          subst next
          exact ⟨rfl, membership, current, decoded⟩
        · simp [Run.planConfiguration, ready, assigned, current, decoded] at planned

def Run.stop (run : Run) (peer : Peer) : Run :=
  { run with cluster := run.cluster.update peer (run.cluster.nodes peer).afterCrash }

def Run.configure (run : Run) (rules : Rules) (peer : Peer) (command : Nat)
    (change : MembershipChange) (result : MembershipLog.MembershipWrite) : Option Run := do
  let next ← run.planConfiguration rules peer command change
  match result with
  | .synced => some (run.writeLocal peer command next)
  | .failed false => some (run.stop peer)
  | .failed true => some ((run.writeLocal peer command next).stop peer)

private theorem Run.configure_keeps_ledger {run after : Run} {rules : Rules} {peer : Peer} {command : Nat}
    {change : MembershipChange} {result : MembershipLog.MembershipWrite}
    (ledger : GrantHistory.Ledger run.cluster)
    (taken : run.configure rules peer command change result = some after) : GrantHistory.Ledger after.cluster := by
  cases plan : run.planConfiguration rules peer command change with
  | none => simp [Run.configure, plan] at taken
  | some next =>
    obtain ⟨appended, _, _⟩ := Run.configurationPlan plan
    obtain ⟨term, vote⟩ := appendMembership_preserves_vote appended
    have written := run.writeLocal_keeps_ledger peer command next ledger
      (by simpa only [Run.replica_hard] using term) (by simpa only [Run.replica_hard] using vote)
    cases result with
    | synced =>
      simp [Run.configure, plan] at taken
      subst after
      exact written
    | failed survives =>
      cases survives <;> simp [Run.configure, plan] at taken <;> subst after
      · exact ledger.crash peer
      · exact written.crash peer

/-- The cluster stores whole entries. Scanning their configuration
slots gives the same result as the one-record storage model. -/
theorem Run.configure_matches_write {run after : Run} {rules : Rules} {peer : Peer} {command : Nat}
    {change : MembershipChange} {result : MembershipLog.MembershipWrite}
    (taken : run.configure rules peer command change result = some after) :
    ∃ written, MembershipLog.writeMembership (run.replica rules peer) (rules.slots (run.cluster.nodes peer))
      (UInt64.ofNat (run.cluster.nodes peer).committed) maxTerm change result = some written ∧
      rules.slots (after.cluster.nodes peer) = written.slots := by
  cases plan : run.planConfiguration rules peer command change with
  | none => simp [Run.configure, plan] at taken
  | some next =>
    obtain ⟨appended, membership, active, decoded⟩ := Run.configurationPlan plan
    cases result with
    | synced =>
      simp [Run.configure, plan] at taken
      subst after
      refine ⟨_, by simp [MembershipLog.writeMembership, appended, active] <;> rfl, ?_⟩
      simp [Run.writeLocal, Cluster.recordProposal, Cluster.update, Rules.slots, decoded]
    | failed survives =>
      cases survives <;> simp [Run.configure, plan] at taken <;> subst after
      · refine ⟨_, by simp [MembershipLog.writeMembership, appended, active] <;> rfl, ?_⟩
        simp [Run.stop, Cluster.update, Node.afterCrash, Rules.slots]
      · refine ⟨_, by simp [MembershipLog.writeMembership, appended, active] <;> rfl, ?_⟩
        simp [Run.stop, Node.afterCrash, Run.writeLocal, Cluster.recordProposal, Cluster.update, Rules.slots, decoded]

/-- The source boundary remains valid whether the record syncs, survives
an error, or is lost. A stopped replica still has to learn what it can apply. -/
theorem Run.configure_keeps_boundary {run after : Run} {rules : Rules} {peer : Peer} {command boundary : Nat}
    {change : MembershipChange} {result : MembershipLog.MembershipWrite}
    (taken : run.configure rules peer command change result = some after)
    (source : MembershipLog.LeaderLog rules.base (rules.slots (run.cluster.nodes peer)) boundary)
    (tip : (run.cluster.nodes peer).hard.lastLogIndex.toNat = (run.cluster.nodes peer).entries.length)
    (atCommit : (UInt64.ofNat (run.cluster.nodes peer).committed).toNat = boundary) :
    MembershipLog.LeaderLog rules.base (rules.slots (after.cluster.nodes peer)) boundary := by
  cases plan : run.planConfiguration rules peer command change with
  | none => simp [Run.configure, plan] at taken
  | some next =>
    -- Inspect the plan before reasoning about the new voter list. It names the
    -- configuration in force at the start of the write.
    obtain ⟨appended, _, _⟩ := Run.configurationPlan plan
    obtain ⟨current, _, active, _, _, _⟩ := appendMembership_has_plan _ _ _ _ _ appended
    rw [Run.activeMembership_from_disk active] at active
    obtain ⟨written, write, recovered⟩ := Run.configure_matches_write taken
    rw [recovered]
    exact MembershipLog.writeMembership_keeps_boundary source active
      (by simpa [Rules.slots, Rules.base] using tip)
      (by simpa [Rules.base] using atCommit) appended write

/-- A failed configuration write ends the ballot and publishes nothing.
The complete entry may survive for a later ballot to recover. -/
theorem Run.failed_configuration_stops {run after : Run} {rules : Rules} {peer : Peer} {command : Nat}
    {change : MembershipChange} {survives : Bool}
    (taken : run.configure rules peer command change (.failed survives) = some after) :
    (after.cluster.nodes peer).online = false ∧ (after.replica rules peer).role.ballot = none ∧
      after.cluster.network = run.cluster.network := by
  cases plan : run.planConfiguration rules peer command change with
  | none => simp [Run.configure, plan] at taken
  | some next =>
    cases survives <;> simp [Run.configure, plan] at taken <;> subst after <;>
      simp [Run.stop, Run.replica_ballot, Cluster.update, Node.afterCrash, Run.writeLocal, Cluster.recordProposal]

def Run.send (run : Run) (rules : Rules) (peer recipient : Peer) (prev count : Nat) : Option Run := do
  let node := run.cluster.nodes peer
  let .leader .. := (run.replica rules peer).role | none
  if !node.online || peer == recipient then none else do
    let append ← node.makeAppend peer recipient prev count
    some { run with cluster := { run.cluster with network := .append append :: run.cluster.network } }

def Run.count (run : Run) (rules : Rules) (slot : Nat) : Option Run := do
  let .acknowledged append ← run.cluster.network[slot]? | none
  let node := run.cluster.nodes append.sender
  let .leader .. := (run.replica rules append.sender).role | none
  if !node.online || node.hard.term != append.term then none else
    some { run with cluster := run.cluster.update append.sender (node.recordMatch append.recipient append.through) }

def Run.commit (run : Run) (rules : Rules) (peer : Peer) : Option Run := do
  let node := run.cluster.nodes peer
  let replica := run.replica rules peer
  let .leader .. := replica.role | none
  if !node.online then none else
    let index := commitAsLeader replica (node.commitMatches peer) node.committed node.indexedTerms
    let committed := if node.committed < index then run.cluster.recordCommit peer index else run.cluster
    let cluster := match (membershipCommitted replica index).role with
      | .follower => committed.update peer { committed.nodes peer with campaign := none, matchIndex := fun _ => 0 }
      | _ => committed
    some { run with cluster }

private theorem Run.send_keeps_ledger {run after : Run} {rules : Rules} {peer recipient : Peer} {prev count : Nat}
    (ledger : GrantHistory.Ledger run.cluster) (taken : run.send rules peer recipient prev count = some after) :
    GrantHistory.Ledger after.cluster := by
  cases role : (run.replica rules peer).role with
  | follower => simp [Run.send, role] at taken
  | candidate _ _ => simp [Run.send, role] at taken
  | leader configuration campaign won =>
    cases packet : (run.cluster.nodes peer).makeAppend peer recipient prev count with
    | none => simp [Run.send, role, packet] at taken
    | some append =>
      simp [Run.send, role, packet] at taken
      obtain ⟨_, rfl⟩ := taken
      exact ledger.replaceNetwork _ (fun _ member => by simpa using member)

private theorem Run.count_keeps_ledger {run after : Run} {rules : Rules} {slot : Nat}
    (ledger : GrantHistory.Ledger run.cluster) (taken : run.count rules slot = some after) :
    GrantHistory.Ledger after.cluster := by
  cases packet : run.cluster.network[slot]? with
  | none => simp [Run.count, packet] at taken
  | some message =>
    cases message with
    | acknowledged append =>
      cases role : (run.replica rules append.sender).role with
      | follower => simp [Run.count, packet, role] at taken
      | candidate _ _ => simp [Run.count, packet, role] at taken
      | leader _ _ _ =>
        simp [Run.count, packet, role] at taken
        obtain ⟨_, rfl⟩ := taken
        exact ledger.update_without_vote rfl rfl (fun _ same => same)
    | _ => simp [Run.count, packet] at taken

private theorem Run.commit_keeps_ledger {run after : Run} {rules : Rules} {peer : Peer}
    (ledger : GrantHistory.Ledger run.cluster) (taken : run.commit rules peer = some after) :
    GrantHistory.Ledger after.cluster := by
  unfold Run.commit at taken
  dsimp only at taken
  split at taken
  · split at taken
    · contradiction
    · cases Option.some.inj taken
      generalize commitAsLeader (run.replica rules peer) ((run.cluster.nodes peer).commitMatches peer)
        (run.cluster.nodes peer).committed (run.cluster.nodes peer).indexedTerms = index
      have committed : GrantHistory.Ledger
          (if (run.cluster.nodes peer).committed < index then run.cluster.recordCommit peer index else run.cluster) := by
        split
        · have updated := ledger.update_without_vote
            (node := { run.cluster.nodes peer with committed := index }) rfl rfl (fun _ same => same)
          exact updated.same_state rfl rfl rfl
        · exact ledger
      split
      · exact committed.update_without_vote rfl rfl (by simp)
      · exact committed
  · contradiction

inductive Event where
  | start (peer : Peer) (write : VoteWrite)
  | request (slot : Nat) (write : VoteWrite)
  | reply (slot : Nat)
  | propose (peer : Peer) (command : Nat)
  | configure (peer : Peer) (command : Nat) (change : MembershipChange)
  | failConfigure (peer : Peer) (command : Nat) (change : MembershipChange) (survives : Bool)
  | send (peer recipient : Peer) (prev count : Nat)
  | append (slot : Nat)
  | failAppend (slot : Nat) (disk : AppendDisk)
  | count (slot : Nat)
  | commit (peer : Peer)
  | drop (slot : Nat)
  | crash (peer : Peer)
  | restart (peer : Peer)

/-- The non-voting disk and network steps do not examine the fixed voter
parameter. Use the same transitions here. -/
def step (rules : Rules) (run : Run) : Event → Option Run
  | .start peer write => run.start rules peer write
  | .request slot write => run.request rules slot write
  | .reply slot => run.reply rules slot
  | .propose peer command => run.propose rules peer command
  | .configure peer command change => run.configure rules peer command change .synced
  | .failConfigure peer command change survives => run.configure rules peer command change (.failed survives)
  | .send peer recipient prev count => run.send rules peer recipient prev count
  | .append slot => (History.step [] run.cluster (.append slot)).map fun cluster => { run with cluster }
  | .failAppend slot disk => (failAppend run.cluster slot disk).map fun cluster => { run with cluster }
  | .count slot => run.count rules slot
  | .commit peer => run.commit rules peer
  | .drop slot => (History.step [] run.cluster (.drop slot)).map fun cluster => { run with cluster }
  | .crash peer => (History.step [] run.cluster (.crash peer)).map fun cluster => { run with cluster }
  | .restart peer => (History.step [] run.cluster (.restart peer)).map fun cluster => { run with cluster }

/-- A leader can send its full logical prefix through the given index.
The storage view may represent part of that prefix with a snapshot. -/
theorem Run.send_prefix {rules : Rules} {run : Run} {sender recipient : Peer} (through : Nat)
    {voters campaign} {won : elected voters campaign = true}
    (leading : (run.replica rules sender).role = .leader voters campaign won)
    (online : (run.cluster.nodes sender).online = true) (other : sender ≠ recipient) :
    let node := run.cluster.nodes sender
    let append : Append := { sender, recipient, term := node.hard.term, request := {
      prevIndex := 0
      prevTerm := 0
      entries := node.entries.take through
      leaderCommit := node.committed } }
    step rules run (.send sender recipient 0 through) =
      some { run with cluster := { run.cluster with network := .append append :: run.cluster.network } } := by
  simp [step, Run.send, leading, online, other, Node.makeAppend, termAt, Node.log, commandLog]

private theorem step_keeps_ledger {rules : Rules} {before after : Run} {event : Event}
    (ledger : GrantHistory.Ledger before.cluster) (taken : step rules before event = some after) :
    GrantHistory.Ledger after.cluster := by
  cases event <;> simp only [step] at taken
  case start => exact Run.start_keeps_ledger ledger taken
  case request => exact Run.request_keeps_ledger ledger taken
  case reply => exact Run.reply_keeps_ledger ledger taken
  case propose => exact Run.propose_keeps_ledger ledger taken
  case configure => exact Run.configure_keeps_ledger ledger taken
  case failConfigure => exact Run.configure_keeps_ledger ledger taken
  case send => exact Run.send_keeps_ledger ledger taken
  case count => exact Run.count_keeps_ledger ledger taken
  case commit => exact Run.commit_keeps_ledger ledger taken
  case append slot =>
    obtain ⟨cluster, sent, same⟩ := Option.map_eq_some_iff.mp taken
    subst after
    cases packet : before.cluster.network[slot]? with
    | none => simp [History.step, packet] at sent
    | some message =>
      cases message with
      | append append =>
        cases online : (before.cluster.nodes append.recipient).online with
        | false => simp [History.step, packet, online] at sent
        | true =>
          simp [History.step, packet, online] at sent
          subst cluster
          exact ledger.append append
      | _ => simp [History.step, packet] at sent
  case failAppend =>
    obtain ⟨cluster, failed, same⟩ := Option.map_eq_some_iff.mp taken
    subst after
    exact ledger.failAppend failed
  case drop slot =>
    cases Option.some.inj taken
    exact ledger.replaceNetwork _ (fun _ member => List.mem_of_mem_eraseIdx member)
  case crash peer =>
    cases Option.some.inj taken
    exact ledger.crash peer
  case restart peer =>
    obtain ⟨cluster, reopened, same⟩ := Option.map_eq_some_iff.mp taken
    subst after
    simp only [History.step] at reopened
    split at reopened
    · contradiction
    · cases Option.some.inj reopened
      exact ledger.update_without_vote rfl rfl (fun _ ballot => ballot)

theorem Run.start_keeps_grants {run after : Run} {rules : Rules} {peer : Peer} {write : VoteWrite}
    (taken : run.start rules peer write = some after) : run.cluster.grants ⊆ after.cluster.grants := by
  cases online : (run.cluster.nodes peer).online with
  | false => simp [Run.start, online] at taken
  | true =>
    cases saved : writeCampaign (run.replica rules peer) rules.base (rules.slots (run.cluster.nodes peer))
        peer maxTerm write with
    | none => simp [Run.start, online, saved] at taken
    | some result =>
      cases live : result.live <;> cases write <;>
        simp [Run.start, online, saved, live] at taken <;> subst after <;>
        first | exact fun _ member => List.mem_cons_of_mem _ member | exact fun _ member => member

theorem Run.request_history {run after : Run} {rules : Rules} {slot : Nat} {write : VoteWrite}
    (taken : run.request rules slot write = some after) :
    run.cluster.grants ⊆ after.cluster.grants ∧ after.wins = run.wins := by
  obtain ⟨_, delivered, rfl⟩ := Run.request_result taken
  exact ⟨deliverVote_keeps_grants delivered, rfl⟩

-- Only votes can add grant records. Only a self vote or a counted
-- reply can add a winner. These fields are independent of log edits.
theorem step_other_history {rules : Rules} {before after : Run} {event : Event}
    (taken : step rules before event = some after)
    (notStart : ∀ peer write, event ≠ .start peer write)
    (notRequest : ∀ slot write, event ≠ .request slot write)
    (notReply : ∀ slot, event ≠ .reply slot) :
    after.cluster.grants = before.cluster.grants ∧ after.wins = before.wins := by
  -- Many actions change only the cluster. Handle those together so we can focus on the
  -- actions that add history records.
  have unchanged {cluster : Cluster} (same : { before with cluster := cluster } = after)
      (grants : cluster.grants = before.cluster.grants) :
      after.cluster.grants = before.cluster.grants ∧ after.wins = before.wins := by
    subst after
    exact ⟨grants, rfl⟩
  cases event <;> simp only [step] at taken
  case start => exact (notStart _ _ rfl).elim
  case request => exact (notRequest _ _ rfl).elim
  case reply => exact (notReply _ rfl).elim
  case propose peer command =>
    cases admitted : before.admitProposal rules peer command <;>
      cases assigned : appendLocal (before.replica rules peer) maxTerm <;>
      simp [Run.propose, admitted, assigned] at taken
    subst after
    exact ⟨rfl, rfl⟩
  case configure peer command change =>
    cases plan : before.planConfiguration rules peer command change <;> simp [Run.configure, plan] at taken
    subst after
    exact ⟨rfl, rfl⟩
  case failConfigure peer command change survives =>
    cases plan : before.planConfiguration rules peer command change <;> cases survives <;>
      simp [Run.configure, plan] at taken <;> subst after <;> exact ⟨rfl, rfl⟩
  case send peer recipient prev count =>
    cases role : (before.replica rules peer).role <;>
      cases packet : (before.cluster.nodes peer).makeAppend peer recipient prev count <;>
      simp [Run.send, role, packet] at taken
    exact unchanged taken.2 rfl
  case append slot =>
    obtain ⟨cluster, sent, same⟩ := Option.map_eq_some_iff.mp taken
    apply unchanged same
    cases packet : before.cluster.network[slot]? with
    | none => simp [History.step, packet] at sent
    | some message =>
      cases message with
      | append append =>
        cases online : (before.cluster.nodes append.recipient).online <;>
          simp [History.step, packet, online] at sent
        subst cluster
        rfl
      | _ => simp [History.step, packet] at sent
  case failAppend =>
    obtain ⟨cluster, failed, same⟩ := Option.map_eq_some_iff.mp taken
    obtain ⟨_, _, _, _, _, rfl⟩ := failAppend_result failed
    exact unchanged same rfl
  case count slot =>
    cases packet : before.cluster.network[slot]? with
    | none => simp [Run.count, packet] at taken
    | some message =>
      cases message with
      | acknowledged append =>
        cases role : (before.replica rules append.sender).role <;> simp [Run.count, packet, role] at taken
        exact unchanged taken.2 rfl
      | _ => simp [Run.count, packet] at taken
  case commit peer =>
    cases role : (before.replica rules peer).role <;> simp [Run.commit, role] at taken
    obtain ⟨_, rfl⟩ := taken
    constructor
    · split <;> split <;> rfl
    · rfl
  case drop =>
    cases Option.some.inj taken
    exact ⟨rfl, rfl⟩
  case crash =>
    cases Option.some.inj taken
    exact ⟨rfl, rfl⟩
  case restart =>
    obtain ⟨cluster, reopened, same⟩ := Option.map_eq_some_iff.mp taken
    simp only [History.step] at reopened
    split at reopened
    · contradiction
    · cases Option.some.inj reopened
      exact unchanged same rfl

theorem step_wins_suffix {rules : Rules} {before after : Run} {event : Event}
    (taken : step rules before event = some after) : before.wins <:+ after.wins := by
  by_cases start : ∃ peer write, event = .start peer write
  · obtain ⟨peer, write, rfl⟩ := start
    simp only [step] at taken
    cases online : (before.cluster.nodes peer).online with
    | false => simp [Run.start, online] at taken
    | true =>
      cases saved : writeCampaign (before.replica rules peer) rules.base (rules.slots (before.cluster.nodes peer))
          peer maxTerm write with
      | none => simp [Run.start, online, saved] at taken
      | some result =>
        cases live : result.live <;> simp [Run.start, online, saved, live] at taken <;> subst after
        · exact List.suffix_refl _
        · exact before.saveBallot_wins_suffix peer _ _
  by_cases reply : ∃ slot, event = .reply slot
  · obtain ⟨slot, rfl⟩ := reply
    obtain ⟨_, _, rfl⟩ := Run.reply_result taken
    exact before.saveBallot_wins_suffix _ _ _
  by_cases request : ∃ slot write, event = .request slot write
  · obtain ⟨slot, write, rfl⟩ := request
    exact (Run.request_history taken).2.symm ▸ List.suffix_refl _
  have unchanged := (step_other_history taken (fun p w h => start ⟨p, w, h⟩)
    (fun s w h => request ⟨s, w, h⟩) (fun s h => reply ⟨s, h⟩)).2
  exact unchanged.symm ▸ List.suffix_refl _

theorem step_keeps_wins {rules : Rules} {before after : Run} {event : Event}
    (taken : step rules before event = some after) : before.wins ⊆ after.wins :=
  (step_wins_suffix taken).subset

inductive Reached (rules : Rules) : Run → Prop where
  | initial : Reached rules {}
  | next {before after : Run} (prior : Reached rules before) (event : Event)
      (taken : step rules before event = some after) : Reached rules after

/-- Every vote in a reachable ballot comes from a matching durable
vote. Membership steps do not let a voter grant twice in one term. -/
theorem Reached.grant_ledger {rules : Rules} {run : Run} (reached : Reached rules run) :
    GrantHistory.Ledger run.cluster := by
  induction reached with
  | initial => exact GrantHistory.Ledger.initial
  | next _ _ taken ledger => exact step_keeps_ledger ledger taken

/-- Every recorded winner keeps a quorum of grants, even after a later
ballot replaces it or a write failure stops its candidate. -/
theorem Reached.winning_quorum {rules : Rules} {run : Run} (reached : Reached rules run)
    {win : Win} (recorded : win ∈ run.wins) :
    elected win.configuration win.campaign = true ∧ GrantHistory.Supported run.cluster.grants win.campaign := by
  induction reached with
  | initial => simp at recorded
  | next prior event taken ih =>
    rename_i before after
    have keep (grants : before.cluster.grants ⊆ after.cluster.grants) (old : win ∈ before.wins) := by
      obtain ⟨quorum, supported⟩ := ih old
      exact (⟨quorum, fun voter vote => grants (supported voter vote)⟩ :
        elected win.configuration win.campaign = true ∧ GrantHistory.Supported after.cluster.grants win.campaign)
    by_cases start : ∃ peer write, event = .start peer write
    · obtain ⟨peer, write, rfl⟩ := start
      by_cases old : win ∈ before.wins
      · exact keep (Run.start_keeps_grants taken) old
      · obtain ⟨_, _, _, _, quorum, supported, _⟩ := Run.started_win_source prior.grant_ledger taken recorded old
        exact ⟨quorum, supported⟩
    by_cases reply : ∃ slot, event = .reply slot
    · obtain ⟨slot, rfl⟩ := reply
      by_cases old : win ∈ before.wins
      · obtain ⟨_, _, rfl⟩ := Run.reply_result taken
        exact keep (fun _ member => member) old
      · obtain ⟨_, _, _, _, _, _, _, quorum, supported, _⟩ := Run.reply_win_source prior.grant_ledger taken recorded old
        exact ⟨quorum, supported⟩
    by_cases request : ∃ slot write, event = .request slot write
    · obtain ⟨slot, write, rfl⟩ := request
      obtain ⟨grants, wins⟩ := Run.request_history taken
      exact keep grants (wins ▸ recorded)
    obtain ⟨grants, wins⟩ := step_other_history taken (fun p w h => start ⟨p, w, h⟩)
      (fun s w h => request ⟨s, w, h⟩) (fun s h => reply ⟨s, h⟩)
    exact keep (grants ▸ List.Subset.refl _) (wins ▸ recorded)

/-- Two past winners whose configurations share a required majority
side name the same candidate in the same term. -/
theorem Reached.same_candidate_on_side {rules : Rules} {run : Run} (reached : Reached rules run)
    {first second : Win} (firstWon : first ∈ run.wins) (secondWon : second ∈ run.wins)
    {voters : List Peer} (firstSide : first.configuration.HasSide voters)
    (secondSide : second.configuration.HasSide voters) (term : first.campaign.term = second.campaign.term) :
    first.campaign.candidate = second.campaign.candidate := by
  obtain ⟨firstQuorum, firstGrants⟩ := reached.winning_quorum firstWon
  obtain ⟨secondQuorum, secondGrants⟩ := reached.winning_quorum secondWon
  obtain ⟨voter, _, a, b⟩ := quorums_intersect_on first.configuration second.configuration voters
    (first.campaign.votes.contains ·) (second.campaign.votes.contains ·) firstSide secondSide firstQuorum secondQuorum
  exact GrantHistory.same_candidate reached.grant_ledger.consistent firstGrants secondGrants term voter a b

end QuorumKit.Raft.History.Changing
