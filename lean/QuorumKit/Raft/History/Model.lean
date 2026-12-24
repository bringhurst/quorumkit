import QuorumKit.Raft.Replica

/-!
# Fixed voter cluster model

Raft replicas agree on a sequence of commands. A leader puts the commands
in order. An election picks that leader for a term, a number that increases
as replicas start new elections. Each candidate votes for itself and asks
its peers to vote. A strict majority wins. Two strict majorities must share
a voter, so that voter must never choose two candidates in the same term.
See Figure 2 and §5.2 of the Raft paper.

A voter writes the term and vote to disk before it sends a grant. A crash
loses the campaign and leaves the vote on disk. The candidate checks the
term on each reply and counts a peer only once. Without these rules a lost
reply, a duplicated packet, or a quick restart could change who wins.

Here the caller chooses timeouts and network delivery. Any queued message
can arrive late, be dropped, or be delivered again. The model starts with
empty command logs. It sends positive vote and append replies. A live
leader counts positive replies from its own term. Leaders use those
matches to advance commit. The grant, winner, proposal, and commit
records track past events. No protocol decision reads them.
-/

namespace QuorumKit.Raft.History

abbrev Peer := UInt64

structure Grant where
  voter : Peer
  term : UInt64
  candidate : Peer

/-- An entry pairs the term stamped by its leader with the command it
ordered. A command number stands for an opaque identity, such as a byte
string. Proofs must compare entries, not just the terms on them. -/
structure Entry where
  term : UInt64
  command : Nat
  deriving DecidableEq

/-- Record the original write of an entry. The old prefix identifies where
it was written and what came before it in the leader's log. A follower
that receives the entry does not produce a new proposal. -/
structure Proposal where
  leader : Peer
  prior : List Entry
  entry : Entry

/-- Record the log at the step where the candidate gets its quorum. The
campaign then leads with this prefix until it loses authority. -/
structure Victory where
  campaign : Campaign
  entries : List Entry

/-- Record the prefix through a leader's commit advance. Followers can
learn that index in a later append. -/
structure CommitRecord where
  leader : Peer
  term : UInt64
  index : Nat
  entries : List Entry

structure Append where
  sender : Peer
  recipient : Peer
  term : UInt64
  request : AppendRequest Entry

/-- The last index covered by the request. A heartbeat covers the
previous index even though the batch is empty. -/
def Append.through (append : Append) : Nat :=
  append.request.prevIndex + append.request.entries.length

inductive Message where
  | request (voter : Peer) (request : VoteRequest)
  | grant (grant : Grant)
  | append (append : Append)
  /-- The request itself models the caller's correlation token. It does
  not represent bytes echoed in a reply. -/
  | acknowledged (append : Append)

structure Node where
  hard : State := { term := 0, votedFor := none, lastLogTerm := 0, lastLogIndex := 0 }
  entries : List Entry := []
  campaign : Option Campaign := none
  matchIndex : Peer → Nat := fun _ => 0
  committed : Nat := 0
  online : Bool := true

structure Cluster where
  nodes : Peer → Node := fun _ => {}
  network : List Message := []
  grants : List Grant := []
  victories : List Victory := []
  proposals : List Proposal := []
  commits : List CommitRecord := []

/-- Election safety uses only the campaigns from the recorded wins. -/
def Cluster.winners (cluster : Cluster) : List Campaign := cluster.victories.map Victory.campaign

@[simp] theorem Cluster.initial_winners : ({} : Cluster).winners = [] := rfl

/-- A slot names a message in the current queue. Delivering it leaves the
message available for replay. Dropping it removes only that copy. -/
inductive Action where
  | timeout (peer : Peer)
  | request (slot : Nat)
  | reply (slot : Nat)
  | propose (peer : Peer) (command : Nat)
  | sendAppend (sender recipient : Peer) (prev count : Nat)
  | append (slot : Nat)
  | appendReply (slot : Nat)
  | advanceCommit (peer : Peer)
  | drop (slot : Nat)
  | crash (peer : Peer)
  | restart (peer : Peer)

def Cluster.update (cluster : Cluster) (peer : Peer) (node : Node) : Cluster :=
  { cluster with nodes := fun id => if id = peer then node else cluster.nodes id }

def Cluster.sendGrant (cluster : Cluster) (grant : Grant) : Cluster :=
  { cluster with network := .grant grant :: cluster.network, grants := grant :: cluster.grants }

def Cluster.saveCampaign (cluster : Cluster) (voters : List Peer) (peer : Peer)
    (node : Node) (campaign : Campaign) : Cluster :=
  { cluster.update peer { node with campaign := some campaign } with
    victories := if elected (.stable voters) campaign then
                   ⟨campaign, node.entries⟩ :: cluster.victories
                 else cluster.victories }

@[simp] theorem Cluster.savedWinners (cluster : Cluster) (voters : List Peer) (peer : Peer)
    (node : Node) (campaign : Campaign) :
    (cluster.saveCampaign voters peer node campaign).winners =
      if elected (.stable voters) campaign then campaign :: cluster.winners else cluster.winners := by
  unfold Cluster.winners Cluster.saveCampaign
  split <;> rfl

def maxTerm : UInt64 := 18446744073709551615

/-- Index zero is the empty prefix. Real entries start at one. This fixed
voter model has no snapshots. -/
def commandLog (entries : List Entry) : LogView Entry :=
  { baseIndex := 0, baseTerm := 0, entries, committed := 0 }

def Node.log (node : Node) : LogView Entry := { commandLog node.entries with committed := node.committed }

/-- The log records and the tip used to compare logs during an election. -/
def Node.diskLog (node : Node) : List Entry × UInt64 × UInt64 :=
  (node.entries, node.hard.lastLogTerm, node.hard.lastLogIndex)

/-- Only a campaign with a quorum can order a new command. Each leader
assigns its own term to the command and writes it at the next index. -/
def Node.propose (node : Node) (voters : List Peer) (command : Nat) : Option Node := do
  let campaign ← node.campaign
  let configuration := Configuration.stable voters
  if won : elected configuration campaign = true then do
    let replica : ReplicaState := { hard := node.hard, role := .leader configuration campaign won }
    let next ← appendLocal replica maxTerm
    some { node with hard := next.hard, entries := node.entries ++ [⟨node.hard.term, command⟩] }
  else
    none

/-- Ask the receiver if its log matches through `prev` before sending the
entries after that index. The message holds a copy as it was at send time.
A heartbeat is an append request with no entries. -/
def Node.makeAppend (node : Node) (sender recipient : Peer) (prev count : Nat) : Option Append := do
  let prevTerm ← termAt Entry.term node.log prev

  -- If the previous index is 6, drop six entries. The first entry we can send is at index
  -- 7.
  let entries := (node.entries.drop prev).take count
  let request : AppendRequest Entry := { prevIndex := prev, prevTerm, entries, leaderCommit := node.committed }
  some { sender, recipient, term := node.hard.term, request }

def Node.planReceive (node : Node) (append : Append) : State × Option AppendEdit :=
  stepAppend node.hard append.term (node.log.mapEntries Entry.term) (append.request.mapEntries Entry.term)

/-- Lean decides the edit from the term view. Apply the same counts to
whole entries so the follower writes the exact commands from the message.
An append can raise the term and make the receiver a follower even on a
log mismatch. The term, vote, and log edit share one durable model step. -/
def Node.receiveAppend (node : Node) (append : Append) : Node :=
  let (hard, edit) := node.planReceive append
  let entries := match edit with
    | none => node.entries
    | some edit => edit.log.apply node.entries append.request.entries
  let campaign := if append.term < node.hard.term then node.campaign else none
  let matchIndex := if campaign.isSome then node.matchIndex else fun _ => 0
  let committed := edit.elim node.committed (·.committed)
  { node with hard, entries, campaign, matchIndex, committed }

/-- A leader remembers the largest reply from each peer in its term.
A replay can neither add another voter nor reduce the peer's match. -/
def Node.recordMatch (node : Node) (peer : Peer) (index : Nat) : Node :=
  { node with matchIndex := fun id => if id = peer then max (node.matchIndex id) index else node.matchIndex id }

def Node.canCountAppendReply (node : Node) (voters : List Peer) (append : Append) : Bool :=
  node.online && node.hard.term == append.term && (node.campaign.any (elected (.stable voters)))

/-- The disk keeps terms, votes, and entries. A node learns its commit
index again after restart. -/
def Node.afterCrash (node : Node) : Node :=
  { node with campaign := none, matchIndex := fun _ => 0, committed := 0, online := false }

/-- A positive reply can enter the network in the step that writes the
successful follower edit. A mismatch or stale term does not acknowledge
any entries. -/
def Cluster.handleAppend (cluster : Cluster) (append : Append) : Cluster :=
  let node := cluster.nodes append.recipient
  let updated := cluster.update append.recipient (node.receiveAppend append)
  { updated with network := if (node.planReceive append).2.isSome then
                              .acknowledged append :: cluster.network
                            else cluster.network }

/-- The self vote is durable before the campaign can win or send requests. -/
def Cluster.start (cluster : Cluster) (voters : List Peer) (peer : Peer) (hard : State)
    (campaign : Campaign) : Cluster :=
  let node := cluster.nodes peer
  let updated := cluster.update peer { node with hard, campaign := none }
  let recorded := { updated with grants := ⟨peer, campaign.term, peer⟩ :: cluster.grants }
  let campaigning := recorded.saveCampaign voters peer { node with hard, matchIndex := fun _ => 0 } campaign

  let request : VoteRequest := ⟨campaign.term, peer, hard.lastLogTerm, hard.lastLogIndex⟩
  let messages := (voters.filter (· != peer)).map (fun voter => Message.request voter request)
  { campaigning with network := messages ++ cluster.network }

/-- Even a refusal can advance the durable term and end the local campaign. -/
def Cluster.handleRequest (cluster : Cluster) (voter : Peer) (request : VoteRequest) : Cluster :=
  let node := cluster.nodes voter
  let (hard, granted) := QuorumKit.Raft.step node.hard request
  let campaign := if hard.term = node.hard.term then node.campaign else none
  let matchIndex := if campaign.isSome then node.matchIndex else fun _ => 0
  let updated := cluster.update voter { node with hard, campaign, matchIndex }

  if granted then updated.sendGrant ⟨voter, request.term, request.candidate⟩ else updated

def Cluster.countGrant (cluster : Cluster) (voters : List Peer) (grant : Grant) (campaign : Campaign) : Cluster :=
  let candidate := grant.candidate
  let reply : VoteReply := ⟨grant.voter, grant.term, grant.term, true⟩
  cluster.saveCampaign voters candidate (cluster.nodes candidate) (recordGrant (.stable voters) campaign reply)

def Cluster.recordProposal (cluster : Cluster) (peer : Peer) (command : Nat) (next : Node) : Cluster :=
  let node := cluster.nodes peer
  let proposal : Proposal := { leader := peer, prior := node.entries, entry := ⟨node.hard.term, command⟩ }
  { cluster.update peer next with proposals := proposal :: cluster.proposals }

/-- The leader can count its own disk directly. Each other voter has to
acknowledge the write. -/
def Node.commitMatches (node : Node) (peer : Peer) (voter : Peer) : Nat :=
  if voter = peer then node.entries.length else node.matchIndex voter

def Node.indexedTerms (node : Node) : List (Nat × UInt64) :=
  (node.entries.zipIdx 1).map fun (entry, index) => (index, entry.term)

def Node.planCommit (node : Node) (voters : List Peer) (peer : Peer) : Option Nat := do
  let campaign ← node.campaign
  let configuration := Configuration.stable voters
  if won : elected configuration campaign = true then
    let replica : ReplicaState := { hard := node.hard, role := .leader configuration campaign won }
    some (commitAsLeader replica (node.commitMatches peer) node.committed node.indexedTerms)
  else
    none

def Cluster.recordCommit (cluster : Cluster) (peer : Peer) (index : Nat) : Cluster :=
  let node := cluster.nodes peer
  let record : CommitRecord := ⟨peer, node.hard.term, index, node.entries.take index⟩
  { cluster.update peer { node with committed := index } with commits := record :: cluster.commits }

def step (voters : List Peer) (cluster : Cluster) : Action → Option Cluster
  | .timeout peer => do
    let node := cluster.nodes peer
    if !node.online then none else do
      let (hard, campaign) ← startElection node.hard (.stable voters) peer maxTerm
      some (cluster.start voters peer hard campaign)
  | .request slot => do
    let .request voter request ← cluster.network[slot]? | none
    if !(cluster.nodes voter).online then none else some (cluster.handleRequest voter request)
  | .reply slot => do
    let .grant grant ← cluster.network[slot]? | none
    let peer := grant.candidate
    let node := cluster.nodes peer
    if !node.online then none else do
      let campaign ← node.campaign
      if elected (.stable voters) campaign then some cluster else some (cluster.countGrant voters grant campaign)
  | .propose peer command => do
    let node := cluster.nodes peer
    if !node.online then none else do
      -- The online check tells us the peer can act. The local proposal rule checks that it
      -- can lead and extend its log.
      let updated ← node.propose voters command
      some (cluster.recordProposal peer command updated)
  | .sendAppend sender recipient prev count => do
    let node := cluster.nodes sender
    if !node.online || sender == recipient || !voters.contains recipient then none else do
      let campaign ← node.campaign
      if elected (.stable voters) campaign then do
        let append ← node.makeAppend sender recipient prev count
        some { cluster with network := .append append :: cluster.network }
      else
        none
  | .append slot => do
    let .append append ← cluster.network[slot]? | none
    let node := cluster.nodes append.recipient
    if !node.online then none else some (cluster.handleAppend append)
  | .appendReply slot => do
    let .acknowledged append ← cluster.network[slot]? | none
    let node := cluster.nodes append.sender
    if node.canCountAppendReply voters append then
      some (cluster.update append.sender (node.recordMatch append.recipient append.through))
    else
      some cluster
  | .advanceCommit peer => do
    let node := cluster.nodes peer
    if !node.online then none else do
      let index ← node.planCommit voters peer
      if node.committed < index then some (cluster.recordCommit peer index) else some cluster
  | .drop slot => some { cluster with network := cluster.network.eraseIdx slot }
  | .crash peer => some (cluster.update peer (cluster.nodes peer).afterCrash)
  | .restart peer =>
    if (cluster.nodes peer).online then none else
      some (cluster.update peer { cluster.nodes peer with online := true })

/-- A history starts with blank stores and can take only executable steps. -/
inductive Reached (voters : List Peer) : Cluster → Prop
  | initial : Reached voters {}
  | next {before after : Cluster} (prior : Reached voters before) (action : Action)
      (taken : step voters before action = some after) : Reached voters after

/-- The steps of one history after an earlier state. Use this to relate
queued messages to earlier actions, even across a crash and restart. -/
inductive Continues (voters : List Peer) (earlier : Cluster) : Cluster → Prop where
  | here : Continues voters earlier earlier
  | next {before after : Cluster} (prior : Continues voters earlier before) (action : Action)
      (taken : step voters before action = some after) : Continues voters earlier after

theorem Continues.trans {voters a b c} (first : Continues voters a b) (second : Continues voters b c) :
    Continues voters a c := by
  induction second with
  | here => exact first
  | next _ action taken ih => exact .next ih action taken

theorem Continues.reached {voters before after} (later : Continues voters before after)
    (earlier : Reached voters before) : Reached voters after := by
  induction later with
  | here => exact earlier
  | next _ action taken ih => exact .next ih action taken

end QuorumKit.Raft.History
