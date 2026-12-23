import QuorumKit.ClusterHistory.Log.TermOrder
import QuorumKit.ClusterHistory.Log.Provenance
import QuorumKit.ClusterHistory.Replication.CommitPrefix
import QuorumKit.ClusterHistory.Runtime.AppendStorage
import QuorumKit.ClusterHistory.Runtime.MembershipWrite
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

@[simp] theorem Run.replica_hard (run : Run) (rules : Rules) (peer : Peer) :
    (run.replica rules peer).hard = (run.cluster.nodes peer).hard := by
  unfold Run.replica
  dsimp only
  split
  · rfl
  · split <;> rfl

theorem Run.activeMembership_from_disk {run : Run} {rules : Rules} {peer : Peer} {current : Membership}
    (active : activeMembership (run.replica rules peer) = some current) :
    current = rules.membership (run.cluster.nodes peer) := by
  unfold Run.replica at active
  dsimp only at active
  split at active
  · simp [activeMembership] at active
  · split at active
    · simpa [activeMembership] using active.symm
    · simp [activeMembership] at active

def Run.saveBallot (run : Run) (peer : Peer) (node : Node) (replica : ReplicaState) : Run :=
  let ballot := replica.role.ballot
  let cluster := run.cluster.update peer { node with hard := replica.hard, campaign := ballot.map Prod.snd }
  let startingVoters := fun id =>
    if id = peer then (ballot.map Prod.fst).getD (run.startingVoters id) else run.startingVoters id
  let wins := match replica.role with
    | .leader configuration campaign _ => ⟨configuration, campaign, node.entries⟩ :: run.wins
    | _ => run.wins
  { cluster, startingVoters, wins }

private theorem Run.saveBallot_wins_suffix (run : Run) (peer : Peer) (node : Node) (replica : ReplicaState) :
    run.wins <:+ (run.saveBallot peer node replica).wins := by
  cases role : replica.role <;> simp [Run.saveBallot, role]

def WinningLog (run : Run) (peer : Peer) (campaign : Campaign) : Prop :=
  ∃ win ∈ run.wins, win.configuration = run.startingVoters peer ∧ win.campaign = campaign ∧
    win.entries <+: (run.cluster.nodes peer).entries

def SavedWins (run : Run) : Prop :=
  ∀ peer campaign, (run.cluster.nodes peer).campaign = some campaign →
    elected (run.startingVoters peer) campaign = true → WinningLog run peer campaign

theorem SavedWins.carry {before after : Run} (known : SavedWins before) (kept : before.wins ⊆ after.wins)
    (peer : Peer) (campaign : Campaign) (active : (before.cluster.nodes peer).campaign = some campaign)
    (voters : after.startingVoters peer = before.startingVoters peer)
    (log : (before.cluster.nodes peer).entries <+: (after.cluster.nodes peer).entries)
    (won : elected (after.startingVoters peer) campaign = true) : WinningLog after peer campaign := by
  obtain ⟨win, member, configuration, ballot, entries⟩ := known peer campaign active (voters ▸ won)
  exact ⟨win, kept member, configuration.trans voters.symm, ballot, entries.trans log⟩

theorem Run.saveBallot_records_wins {run : Run} (known : SavedWins run) (peer : Peer) (node : Node)
    (replica : ReplicaState) (waits : ∀ voters campaign, replica.role = .candidate voters campaign →
      elected voters campaign ≠ true) : SavedWins (run.saveBallot peer node replica) := by
  intro id campaign active electedHere
  by_cases same : id = peer
  · subst id
    cases role : replica.role with
    | follower => simp [Run.saveBallot, Role.ballot, Cluster.update, role] at active
    | candidate voters pending =>
      have equal : pending = campaign := by simpa [Run.saveBallot, Role.ballot, Cluster.update, role] using active
      subst campaign
      exact (waits voters pending role (by simpa [Run.saveBallot, Role.ballot, role] using electedHere)).elim
    | leader voters winner won =>
      have equal : winner = campaign := by simpa [Run.saveBallot, Role.ballot, Cluster.update, role] using active
      subst campaign
      exact ⟨⟨voters, winner, node.entries⟩, by simp [Run.saveBallot, role], by simp [Run.saveBallot, Role.ballot, role],
        rfl, by simp [Run.saveBallot, Cluster.update]⟩
  · exact known.carry (run.saveBallot_wins_suffix peer node replica).subset id campaign
      (by simpa [Run.saveBallot, Cluster.update, same] using active)
      (by simp [Run.saveBallot, same]) (by simp [Run.saveBallot, Cluster.update, same]) electedHere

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
        obtain ⟨synced, source, identity, term, _, supported, _, _⟩ := writeCampaign_supports taken live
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

/-- Record the self vote before adding any live ballot. A new term
puts earlier grants from this candidate in the past. -/
private theorem record_self_vote {cluster : Cluster} {peer : Peer} {node : Node}
    (ledger : GrantHistory.Ledger cluster) (cleared : node.campaign = none)
    (raised : (cluster.nodes peer).hard.term < node.hard.term) (vote : node.hard.votedFor = some peer) :
    GrantHistory.Ledger { cluster.update peer node with grants := ⟨peer, node.hard.term, peer⟩ :: cluster.grants } := by
  have saved := ledger.update (node := node) (peer := peer) (by
    intro grant member same
    have held := ledger.durable grant member
    rw [same] at held
    exact GrantHistory.holds_later held (UInt64.le_of_lt raised) (fun _ eq _ => (UInt64.ne_of_lt raised eq).elim))
    (by simp [cleared])
  exact saved.record (by simp [Cluster.update]) (by simpa [Cluster.update] using vote)

private theorem requests_keep_grants (cluster : Cluster) (requests : List VoteFlight) :
    ∀ grant, Message.grant grant ∈ requests.map (fun sent => Message.request sent.ticket.voter sent.request) ++
      cluster.network → Message.grant grant ∈ cluster.network := by
  intro grant member
  rcases List.mem_append.mp member with new | queued
  · obtain ⟨_, _, eq⟩ := List.mem_map.mp new
    contradiction
  · exact queued

/-- Starting a ballot only adds the self vote on disk. If the write
fails, the ledger can include a vote the stopped node never used. -/
theorem Run.start_keeps_ledger {run after : Run} {rules : Rules} {peer : Peer} {write : VoteWrite}
    (ledger : GrantHistory.Ledger run.cluster) (started : run.start rules peer write = some after) :
    GrantHistory.Ledger after.cluster := by
  let node := run.cluster.nodes peer
  let state := run.replica rules peer
  cases online : (run.cluster.nodes peer).online with
  | false => simp [Run.start, online] at started
  | true =>
    simp only [Run.start, online, Bool.not_true, Bool.false_eq_true, ite_false] at started
    cases taken : writeCampaign (run.replica rules peer) rules.base (rules.slots (run.cluster.nodes peer))
      peer maxTerm write with
    | none => simp [taken] at started
    | some result =>
      have disk := writeCampaign_disk taken
      cases live : result.live with
      | none =>
        let stopped := { node.afterCrash with hard := result.durable }
        have failed (advance : state.hard.term < result.durable.term ∧ result.durable.votedFor = some peer) :
            GrantHistory.Ledger { run.cluster.update peer stopped with
                grants := ⟨peer, result.durable.term, peer⟩ :: run.cluster.grants } :=
          record_self_vote ledger rfl (by simpa [state, stopped] using advance.1) advance.2
        cases write <;> simp [taken, live, CampaignWrite.voteFlights] at started <;> subst after
        · exact (failed disk).same_state rfl rfl rfl
        · have old : result.durable = node.hard := by simpa [state, node] using disk
          exact (ledger.crash peer).same_state (by simp only [old]; rfl) rfl rfl
        · exact (failed disk).same_state rfl rfl rfl
      | some liveState =>
        obtain ⟨synced, campaign, ballot, term, vote, supported, durable, owner⟩ := writeCampaign_supports taken live
        subst write
        have raised : (run.cluster.nodes peer).hard.term < result.durable.term := by
          simpa [state] using disk.1
        let cleared := { node with hard := result.durable, campaign := none, matchIndex := fun _ => 0 }
        have recorded := record_self_vote (node := cleared) ledger rfl raised vote
        let running := { cleared with campaign := some campaign }
        have runningLedger := recorded.update (peer := peer) (node := running) (by
          intro g member same
          simpa [same, Cluster.update] using recorded.durable g member) (by
          intro c active
          cases Option.some.inj active
          refine ⟨owner, ?_⟩
          intro voter member
          apply List.mem_cons.mpr ∘ Or.inl
          change (⟨voter, campaign.term, campaign.candidate⟩ : Grant) = ⟨peer, result.durable.term, peer⟩
          simpa only [term] using List.mem_singleton.mp (supported voter member))
        simp [taken, live] at started
        subst after
        have sent := runningLedger.replaceNetwork _ (requests_keep_grants run.cluster (result.voteFlights 0 0))
        apply sent.same_state
        · funext id
          by_cases same : id = peer <;>
            simp [Run.saveBallot, Cluster.update, same, ballot, running, cleared, durable, node, online]
        · rfl
        · rfl

/-- A campaign that wins on its self vote records the voters and log
it read before advancing the term. No failed write records a winner. -/
theorem Run.started_win_source {run after : Run} {rules : Rules} {peer : Peer} {write : VoteWrite} {win : Win}
    (ledger : GrantHistory.Ledger run.cluster) (started : run.start rules peer write = some after)
    (recorded : win ∈ after.wins) (new : win ∉ run.wins) :
    write = .written ∧ win.configuration = (rules.membership (run.cluster.nodes peer)).configuration ∧
      win.campaign.candidate = peer ∧ win.entries = (run.cluster.nodes peer).entries ∧
      elected win.configuration win.campaign = true ∧ GrantHistory.Supported after.cluster.grants win.campaign ∧
      (after.cluster.nodes peer).hard.term = win.campaign.term := by
  have nextLedger := Run.start_keeps_ledger ledger started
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
        exact (new recorded).elim
      | some state =>
        obtain ⟨synced, campaign, ballot, term, _, _, durable, _⟩ := writeCampaign_supports taken live
        subst write
        simp [taken, live] at started
        subst after
        cases role : state.role with
        | follower => exact (new (by simpa [Run.saveBallot, role] using recorded)).elim
        | candidate _ _ => exact (new (by simpa [Run.saveBallot, role] using recorded)).elim
        | leader configuration winner won =>
          simp [Run.saveBallot, role] at recorded
          rcases recorded with rfl | old
          · simp only [role, Role.ballot, Option.some.injEq, Prod.mk.injEq] at ballot
            obtain ⟨owner, known⟩ := nextLedger.campaigns peer winner (by
              simp [Run.saveBallot, Cluster.update, role, Role.ballot])
            refine ⟨rfl, ballot.1, owner, rfl, won, known, ?_⟩
            simpa [Run.saveBallot, Cluster.update, durable, ballot.2] using term
          · exact (new old).elim

/-- A new request leaves a synced campaign for a remote voter in its
recovered configuration. It names the candidate's disk tip before
that campaign changed the term. -/
theorem Run.started_request_source {run after : Run} {rules : Rules} {peer voter : Peer} {write : VoteWrite}
    {request : VoteRequest} (started : run.start rules peer write = some after)
    (queued : Message.request voter request ∈ after.cluster.network)
    (new : Message.request voter request ∉ run.cluster.network) :
    write = .written ∧ request.candidate = peer ∧ voter ≠ peer ∧
      isVoter (rules.membership (run.cluster.nodes peer)).configuration voter = true ∧
      request.term = (after.cluster.nodes peer).hard.term ∧ (after.cluster.nodes peer).hard.votedFor = some peer ∧
      request.lastLogTerm = (run.cluster.nodes peer).hard.lastLogTerm ∧
      request.lastLogIndex = (run.cluster.nodes peer).hard.lastLogIndex ∧
      (after.cluster.nodes peer).entries = (run.cluster.nodes peer).entries := by
  cases online : (run.cluster.nodes peer).online with
  | false => simp [Run.start, online] at started
  | true =>
    cases saved : writeCampaign (run.replica rules peer) rules.base (rules.slots (run.cluster.nodes peer))
        peer maxTerm write with
    | none => simp [Run.start, online, saved] at started
    | some result =>
      cases running : result.live with
      | none =>
        simp [Run.start, online, saved, running, CampaignWrite.voteFlights] at started
        subst after
        exact (new queued).elim
      | some live =>
        simp [Run.start, online, saved, running] at started
        subst after
        rcases List.mem_append.mp queued with sent | old
        · obtain ⟨flight, issued, message⟩ := List.mem_map.mp sent
          obtain ⟨rfl, rfl⟩ := Message.request.inj message
          obtain ⟨synced, campaign, role, target, remote, _, named⟩ := result.voteFlight_source saved running issued
          obtain ⟨_, original, ballot, term, vote, _, hard, identity⟩ := writeCampaign_supports saved running
          rw [role, Role.ballot] at ballot
          have same := (Prod.mk.inj (Option.some.inj ballot)).2
          subst original
          obtain ⟨tipIndex, tipTerm⟩ := writeCampaign_keeps_tip saved
          refine ⟨synced, (congrArg VoteRequest.candidate named).trans identity, identity ▸ remote, target, ?_, ?_,
            (congrArg VoteRequest.lastLogTerm named).trans (by simpa using tipTerm),
            (congrArg VoteRequest.lastLogIndex named).trans (by simpa using tipIndex), ?_⟩
          · simpa [Run.saveBallot, Cluster.update, hard, term] using congrArg VoteRequest.term named
          · simpa [Run.saveBallot, Cluster.update, hard] using vote
          · simp [Run.saveBallot, Cluster.update]
        · exact (new old).elim

def Run.request (run : Run) (rules : Rules) (slot : Nat) (write : VoteWrite) : Option Run := do
  let .request voter request ← run.cluster.network[slot]? | none
  let configuration := (rules.membership (run.cluster.nodes voter)).configuration
  if !isVoter configuration voter || !isVoter configuration request.candidate then
    none
  else
    let cluster ← deliverVote run.cluster slot write
    some { run with cluster }

theorem Run.request_result {run after : Run} {rules : Rules} {slot : Nat} {write : VoteWrite}
    (taken : run.request rules slot write = some after) :
    ∃ cluster, deliverVote run.cluster slot write = some cluster ∧ after = { run with cluster } := by
  cases packet : run.cluster.network[slot]? with
  | none => simp [Run.request, packet] at taken
  | some message =>
    cases message with
    | grant _ | append _ | acknowledged _ => simp [Run.request, packet] at taken
    | request voter request =>
      cases receiver : isVoter (rules.membership (run.cluster.nodes voter)).configuration voter <;>
        cases candidate : isVoter (rules.membership (run.cluster.nodes voter)).configuration request.candidate <;>
        simp [Run.request, packet, receiver, candidate] at taken
      cases delivered : deliverVote run.cluster slot write with
      | none => simp [delivered] at taken
      | some cluster =>
        simp [delivered] at taken
        exact ⟨cluster, rfl, taken.symm⟩

/-- A receiver checks its current voters before delivering the request.
The disk rules for an accepted request are the same for every voter set. -/
theorem Run.request_keeps_ledger {run after : Run} {rules : Rules} {slot : Nat} {write : VoteWrite}
    (ledger : GrantHistory.Ledger run.cluster) (taken : run.request rules slot write = some after) :
    GrantHistory.Ledger after.cluster := by
  obtain ⟨_, delivered, rfl⟩ := Run.request_result taken
  exact ledger.deliverVote delivered

def Run.reply (run : Run) (rules : Rules) (slot : Nat) : Option Run := do
  let .grant grant ← run.cluster.network[slot]? | none
  let node := run.cluster.nodes grant.candidate
  let replica := run.replica rules grant.candidate
  if !node.online then none else
    match replica.role with
    | .candidate .. =>
      let next := receiveVoteReply replica ⟨grant.voter, grant.term, grant.term, true⟩
      some (run.saveBallot grant.candidate node next)
    | _ => none

theorem Run.reply_transition {run after : Run} {rules : Rules} {slot : Nat}
    (taken : run.reply rules slot = some after) :
    ∃ grant configuration campaign, run.cluster.network[slot]? = some (.grant grant) ∧
      (run.replica rules grant.candidate).role = .candidate configuration campaign ∧
      after = run.saveBallot grant.candidate (run.cluster.nodes grant.candidate)
        (receiveVoteReply (run.replica rules grant.candidate) ⟨grant.voter, grant.term, grant.term, true⟩) := by
  cases packet : run.cluster.network[slot]? with
  | none => simp [Run.reply, packet] at taken
  | some message =>
    cases message with
    | request _ _ | append _ | acknowledged _ => simp [Run.reply, packet] at taken
    | grant grant =>
      cases online : (run.cluster.nodes grant.candidate).online with
      | false => simp [Run.reply, packet, online] at taken
      | true =>
        cases role : (run.replica rules grant.candidate).role with
        | follower | leader _ _ _ => simp [Run.reply, packet, online, role] at taken
        | candidate configuration campaign =>
          simp [Run.reply, packet, online, role] at taken
          exact ⟨grant, configuration, campaign, rfl, role, taken.symm⟩

theorem Run.reply_result {run after : Run} {rules : Rules} {slot : Nat}
    (taken : run.reply rules slot = some after) :
    ∃ grant, run.cluster.network[slot]? = some (.grant grant) ∧
      after = run.saveBallot grant.candidate (run.cluster.nodes grant.candidate)
        (receiveVoteReply (run.replica rules grant.candidate) ⟨grant.voter, grant.term, grant.term, true⟩) := by
  obtain ⟨grant, _, _, selected, _, saved⟩ := Run.reply_transition taken
  exact ⟨grant, selected, saved⟩

theorem Run.candidate_waiting {run : Run} {rules : Rules} {peer configuration campaign}
    (role : (run.replica rules peer).role = .candidate configuration campaign) :
    elected configuration campaign ≠ true := by
  unfold Run.replica at role
  dsimp only at role
  split at role
  · contradiction
  · split at role
    · contradiction
    · rename_i _ waiting
      obtain ⟨rfl, rfl⟩ := Role.candidate.inj role
      exact waiting

private theorem Run.selected_grant {run : Run} {rules : Rules} {slot : Nat} {grant : Grant}
    (ledger : GrantHistory.Ledger run.cluster) (packet : run.cluster.network[slot]? = some (.grant grant))
    {configuration : Configuration} {campaign : Campaign}
    (ballot : (receiveVoteReply (run.replica rules grant.candidate) ⟨grant.voter, grant.term, grant.term, true⟩).role.ballot =
      some (configuration, campaign)) :
    campaign.candidate = grant.candidate ∧ GrantHistory.Supported run.cluster.grants campaign := by
  apply GrantHistory.count_selected_grant _ grant (ledger.network grant (List.mem_of_getElem? packet)) _ ballot
  intro oldVoters old active
  rw [Run.replica_ballot] at active
  obtain ⟨actual, found, same⟩ := Option.map_eq_some_iff.mp active
  obtain ⟨_, rfl⟩ := Prod.mk.inj same
  exact ledger.campaigns grant.candidate actual found

/-- Counting a selected grant preserves the ledger. A candidate can
carry its ballot into leadership without changing its durable vote. -/
theorem Run.reply_keeps_ledger {run after : Run} {rules : Rules} {slot : Nat}
    (ledger : GrantHistory.Ledger run.cluster) (taken : run.reply rules slot = some after) :
    GrantHistory.Ledger after.cluster := by
  obtain ⟨grant, queued, rfl⟩ := Run.reply_result taken
  let state := run.replica rules grant.candidate
  let reply : VoteReply := ⟨grant.voter, grant.term, grant.term, true⟩
  obtain ⟨monotone, unchanged⟩ := GrantHistory.receive_reply_preserves_vote state reply
  apply ledger.update
  · intro old member atPeer
    have held := ledger.durable old member
    rw [atPeer, ← Run.replica_hard run rules grant.candidate] at held
    exact GrantHistory.holds_later held monotone (fun _ term vote => (unchanged term).symm.trans vote)
  · intro counted active
    -- Read the saved candidate and its starting voters together.
    change (receiveVoteReply state reply).role.ballot.map Prod.snd = some counted at active
    cases ballot : (receiveVoteReply state reply).role.ballot with
    | none => simp [ballot] at active
    | some pair =>
      obtain ⟨configuration, campaign⟩ := pair
      simp [ballot] at active
      subst counted
      exact Run.selected_grant ledger queued ballot

/-- A reply that wins a campaign uses the ballot's starting voters.
The winner carries the candidate's log at the time it counts the vote. -/
theorem Run.reply_win_source {run after : Run} {rules : Rules} {slot : Nat} {win : Win}
    (ledger : GrantHistory.Ledger run.cluster) (taken : run.reply rules slot = some after)
    (recorded : win ∈ after.wins) (new : win ∉ run.wins) :
    ∃ grant, run.cluster.network[slot]? = some (.grant grant) ∧
      win.configuration = run.startingVoters grant.candidate ∧ win.campaign.candidate = grant.candidate ∧
      win.entries = (run.cluster.nodes grant.candidate).entries ∧ grant.term = win.campaign.term ∧
      grant.voter ∈ win.campaign.votes ∧ elected win.configuration win.campaign = true ∧
      GrantHistory.Supported after.cluster.grants win.campaign ∧
      (∃ prior, (run.replica rules grant.candidate).role = .candidate win.configuration prior ∧
        prior.term = win.campaign.term) := by
  obtain ⟨grant, _, _, queued, active, rfl⟩ := Run.reply_transition taken
  let state := run.replica rules grant.candidate
  let reply : VoteReply := ⟨grant.voter, grant.term, grant.term, true⟩
  change win ∈ (run.saveBallot grant.candidate (run.cluster.nodes grant.candidate) (receiveVoteReply state reply)).wins
    at recorded
  cases role : (receiveVoteReply state reply).role with
  | follower => exact (new (by simpa [Run.saveBallot, role] using recorded)).elim
  | candidate _ _ => exact (new (by simpa [Run.saveBallot, role] using recorded)).elim
  | leader configuration campaign won =>
    simp [Run.saveBallot, role] at recorded
    rcases recorded with rfl | old
    · have ballot : (receiveVoteReply state reply).role.ballot = some (configuration, campaign) := by
        simp [role, Role.ballot]
      obtain ⟨prior, source, round⟩ := receiveVoteReply_ballot_round ballot
      have waiting : state.role = .candidate configuration prior := by
        rw [active, Role.ballot] at source
        obtain ⟨rfl, rfl⟩ := Prod.mk.inj (Option.some.inj source)
        exact active
      rw [Run.replica_ballot] at source
      obtain ⟨_, _, same⟩ := Option.map_eq_some_iff.mp source
      obtain ⟨owner, known⟩ := Run.selected_grant ledger queued ballot
      obtain ⟨term, voter⟩ := receiveVoteReply_winning_vote active (Run.candidate_waiting active) role
      exact ⟨grant, queued, (congrArg Prod.fst same).symm, owner, rfl, term, voter, won, known, prior, waiting, round.symm⟩
    · exact (new old).elim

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
  | .append slot => (ClusterHistory.step [] run.cluster (.append slot)).map fun cluster => { run with cluster }
  | .failAppend slot disk => (failAppend run.cluster slot disk).map fun cluster => { run with cluster }
  | .count slot => run.count rules slot
  | .commit peer => run.commit rules peer
  | .drop slot => (ClusterHistory.step [] run.cluster (.drop slot)).map fun cluster => { run with cluster }
  | .crash peer => (ClusterHistory.step [] run.cluster (.crash peer)).map fun cluster => { run with cluster }
  | .restart peer => (ClusterHistory.step [] run.cluster (.restart peer)).map fun cluster => { run with cluster }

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
    | none => simp [ClusterHistory.step, packet] at sent
    | some message =>
      cases message with
      | append append =>
        cases online : (before.cluster.nodes append.recipient).online with
        | false => simp [ClusterHistory.step, packet, online] at sent
        | true =>
          simp [ClusterHistory.step, packet, online] at sent
          subst cluster
          exact ledger.append append
      | _ => simp [ClusterHistory.step, packet] at sent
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
    simp only [ClusterHistory.step] at reopened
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
    | none => simp [ClusterHistory.step, packet] at sent
    | some message =>
      cases message with
      | append append =>
        cases online : (before.cluster.nodes append.recipient).online <;>
          simp [ClusterHistory.step, packet, online] at sent
        subst cluster
        rfl
      | _ => simp [ClusterHistory.step, packet] at sent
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
    simp only [ClusterHistory.step] at reopened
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

end QuorumKit.ClusterHistory.Changing
