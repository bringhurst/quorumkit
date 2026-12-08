import QuorumKit.ClusterHistory.Model.AppendFailure
import QuorumKit.ClusterHistory.Runtime.VoteFlights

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

namespace QuorumKit.ClusterHistory.Changing

inductive Command where
  | data
  | barrier
  | voters (configuration : Configuration)

def Command.configuration : Command → Option Configuration
  | .voters configuration => some configuration
  | _ => none

structure Rules where
  initial : Configuration
  decode : Nat → Command

def Rules.slots (rules : Rules) (node : Node) : List (Option Configuration) :=
  node.entries.map fun entry => (rules.decode entry.command).configuration

def Rules.base (rules : Rules) : Membership := ⟨0, rules.initial⟩

def Rules.membership (rules : Rules) (node : Node) : Membership :=
  MembershipLog.recover rules.base (rules.slots node)

structure Win where
  configuration : Configuration
  campaign : Campaign
  entries : List Entry

structure Run where
  -- The changing history uses its own win records. The fixed-voter win
  -- list in Cluster is not used here.
  cluster : Cluster := {}
  startingVoters : Peer → Configuration := fun _ => .stable []
  wins : List Win := []

def Run.replica (run : Run) (rules : Rules) (peer : Peer) : ReplicaState :=
  let node := run.cluster.nodes peer
  match node.campaign with
  | none => { hard := node.hard, role := .follower }
  | some campaign =>
    let configuration := run.startingVoters peer
    if won : elected configuration campaign = true then
      { hard := node.hard, role := .leader configuration campaign won,
        leaderMembership := some (rules.membership node) }
    else
      { hard := node.hard, role := .candidate configuration campaign }

theorem Run.replica_ballot (run : Run) (rules : Rules) (peer : Peer) :
    (run.replica rules peer).role.ballot = (run.cluster.nodes peer).campaign.map (run.startingVoters peer, ·) := by
  unfold Run.replica
  dsimp only
  split <;> rename_i _ same
  · simp [same, Role.ballot]
  · split <;> simp [same, Role.ballot]

private def Run.saveBallot (run : Run) (peer : Peer) (node : Node) (replica : ReplicaState) : Run :=
  let ballot := replica.role.ballot
  let cluster := run.cluster.update peer { node with hard := replica.hard, campaign := ballot.map Prod.snd }
  let startingVoters := fun id =>
    if id = peer then (ballot.map Prod.fst).getD (run.startingVoters id) else run.startingVoters id
  let wins := match replica.role with
    | .leader configuration campaign _ => ⟨configuration, campaign, node.entries⟩ :: run.wins
    | _ => run.wins
  { cluster, startingVoters, wins }

/-- Stop on a failed self vote. The vote on disk can survive without a
live ballot or a request in the network. -/
def Run.start (run : Run) (rules : Rules) (peer : Peer) (write : VoteWrite) : Option Run := do
  let node := run.cluster.nodes peer
  if !node.online then none else do
    let result ← writeCampaign (run.replica rules peer) rules.base (rules.slots node) peer maxTerm write
    let updated := match result.live with
      | some live => run.saveBallot peer { node with matchIndex := fun _ => 0 } live
      | none => { run with cluster := run.cluster.update peer { node.afterCrash with hard := result.durable } }
    let requests := (result.voteFlights 0 0).map fun sent => Message.request sent.ticket.voter sent.request
    let grants := match write with
      | .lost => updated.cluster.grants
      | .written | .survived => ⟨peer, result.durable.term, peer⟩ :: updated.cluster.grants
    some { updated with cluster := { updated.cluster with network := requests ++ run.cluster.network, grants } }

/-- A newly started live ballot uses the recovered voter set and its
self vote is in the disk history. A failed start has no live ballot. -/
theorem Run.started_uses_disk_voters {run after : Run} {rules : Rules} {peer : Peer} {write : VoteWrite}
    {configuration : Configuration} {campaign : Campaign}
    (started : run.start rules peer write = some after)
    (ballot : (after.replica rules peer).role.ballot = some (configuration, campaign)) :
    write = .written ∧ configuration = (rules.membership (run.cluster.nodes peer)).configuration ∧
      GrantHistory.Supported after.cluster.grants campaign := by
  rw [Run.replica_ballot] at ballot
  cases online : (run.cluster.nodes peer).online with
  | false => simp [Run.start, online] at started
  | true =>
    simp only [Run.start, online, Bool.not_true, Bool.false_eq_true, ite_false] at started
    cases taken : writeCampaign (run.replica rules peer) rules.base (rules.slots (run.cluster.nodes peer))
      peer maxTerm write with
    | none => simp [taken] at started
    | some result =>
      cases live : result.live with
      | none =>
        simp [taken, live] at started
        subst after
        simp [Cluster.update, Node.afterCrash] at ballot
      | some replica =>
        obtain ⟨synced, source, identity, term, _, supported⟩ := writeCampaign_supports taken live
        subst write
        simp [taken, live] at started
        subst after
        simp [Run.saveBallot, Cluster.update, identity] at ballot
        rcases ballot with ⟨rfl, rfl⟩
        refine ⟨rfl, rfl, ?_⟩
        intro voter counted
        have grant := List.mem_singleton.mp (supported voter counted)
        change (⟨voter, source.term, source.candidate⟩ : Grant) ∈ _
        rw [grant, ← term]
        exact List.mem_cons_self

private def Run.request (run : Run) (rules : Rules) (slot : Nat) (write : VoteWrite) : Option Run := do
  let .request voter request ← run.cluster.network[slot]? | none
  let configuration := (rules.membership (run.cluster.nodes voter)).configuration
  if !isVoter configuration voter || !isVoter configuration request.candidate then
    none
  else
    let cluster ← deliverVote run.cluster slot write
    some { run with cluster }

private def Run.reply (run : Run) (rules : Rules) (slot : Nat) : Option Run := do
  let .grant grant ← run.cluster.network[slot]? | none
  let node := run.cluster.nodes grant.candidate
  let replica := run.replica rules grant.candidate
  if !node.online then none else
    match replica.role with
    | .candidate .. =>
      let next := receiveVoteReply replica ⟨grant.voter, grant.term, grant.term, true⟩
      some (run.saveBallot grant.candidate node next)
    | _ => none

private def Run.writeLocal (run : Run) (peer : Peer) (command : Nat) (next : ReplicaState) : Run :=
  let node := run.cluster.nodes peer
  let entries := node.entries ++ [⟨node.hard.term, command⟩]
  { run with cluster := run.cluster.recordProposal peer command { node with hard := next.hard, entries } }

private def Run.propose (run : Run) (rules : Rules) (peer : Peer) (command : Nat) : Option Run := do
  let node := run.cluster.nodes peer
  let replica := run.replica rules peer
  if !node.online then none else do
    match rules.decode command with
    | .voters _ => none
    | .barrier => pure ()
    | .data =>
      let current ← activeMembership replica
      match current.configuration with
      | .joint .. => none
      | .stable _ => if current.index ≤ node.committed then pure () else none
    let next ← appendLocal replica maxTerm
    some (run.writeLocal peer command next)

private def Run.configure (run : Run) (rules : Rules) (peer : Peer) (command : Nat)
    (change : MembershipChange) : Option Run := do
  let node := run.cluster.nodes peer
  let replica := run.replica rules peer
  if !node.online then none else do
    match change with
    | .finish => pure ()
    | .start voters =>
      -- The model uses the current tip as the learner barrier. With an
      -- empty log a learner must still acknowledge an append.
      let scores := fun voter => if node.matchIndex voter = 0 then none else some (node.matchIndex voter)
      if membershipCaughtUp replica voters scores then pure () else none
    let next ← appendMembership replica (UInt64.ofNat node.committed) maxTerm change
    let expected ← activeMembership next
    let .voters configuration := rules.decode command | none
    if configuration = expected.configuration then some (run.writeLocal peer command next) else none

private def Run.send (run : Run) (rules : Rules) (peer recipient : Peer) (prev count : Nat) : Option Run := do
  let node := run.cluster.nodes peer
  let .leader .. := (run.replica rules peer).role | none
  if !node.online || peer == recipient then none else do
    let append ← node.makeAppend peer recipient prev count
    some { run with cluster := { run.cluster with network := .append append :: run.cluster.network } }

private def Run.count (run : Run) (rules : Rules) (slot : Nat) : Option Run := do
  let .acknowledged append ← run.cluster.network[slot]? | none
  let node := run.cluster.nodes append.sender
  let .leader .. := (run.replica rules append.sender).role | none
  if !node.online || node.hard.term != append.term then none else
    some { run with cluster := run.cluster.update append.sender (node.recordMatch append.recipient append.through) }

private def Run.commit (run : Run) (rules : Rules) (peer : Peer) : Option Run := do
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

inductive Event where
  | start (peer : Peer) (write : VoteWrite)
  | request (slot : Nat) (write : VoteWrite)
  | reply (slot : Nat)
  | propose (peer : Peer) (command : Nat)
  | configure (peer : Peer) (command : Nat) (change : MembershipChange)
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
  | .configure peer command change => run.configure rules peer command change
  | .send peer recipient prev count => run.send rules peer recipient prev count
  | .append slot => (ClusterHistory.step [] run.cluster (.append slot)).map fun cluster => { run with cluster }
  | .failAppend slot disk => (failAppend run.cluster slot disk).map fun cluster => { run with cluster }
  | .count slot => run.count rules slot
  | .commit peer => run.commit rules peer
  | .drop slot => (ClusterHistory.step [] run.cluster (.drop slot)).map fun cluster => { run with cluster }
  | .crash peer => (ClusterHistory.step [] run.cluster (.crash peer)).map fun cluster => { run with cluster }
  | .restart peer => (ClusterHistory.step [] run.cluster (.restart peer)).map fun cluster => { run with cluster }

inductive Reached (rules : Rules) : Run → Prop where
  | initial : Reached rules {}
  | next {before after : Run} (prior : Reached rules before) (event : Event)
      (taken : step rules before event = some after) : Reached rules after

end QuorumKit.ClusterHistory.Changing
