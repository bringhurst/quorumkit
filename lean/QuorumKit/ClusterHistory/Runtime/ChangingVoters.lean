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

private theorem Run.activeMembership_from_disk {run : Run} {rules : Rules} {peer : Peer} {current : Membership}
    (active : activeMembership (run.replica rules peer) = some current) :
    current = rules.membership (run.cluster.nodes peer) := by
  unfold Run.replica at active
  dsimp only at active
  split at active
  · simp [activeMembership] at active
  · split at active
    · simpa [activeMembership] using active.symm
    · simp [activeMembership] at active

private def Run.saveBallot (run : Run) (peer : Peer) (node : Node) (replica : ReplicaState) : Run :=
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

private def WinningLog (run : Run) (peer : Peer) (campaign : Campaign) : Prop :=
  ∃ win ∈ run.wins, win.configuration = run.startingVoters peer ∧ win.campaign = campaign ∧
    win.entries <+: (run.cluster.nodes peer).entries

private def SavedWins (run : Run) : Prop :=
  ∀ peer campaign, (run.cluster.nodes peer).campaign = some campaign →
    elected (run.startingVoters peer) campaign = true → WinningLog run peer campaign

private theorem SavedWins.carry {before after : Run} (known : SavedWins before) (kept : before.wins ⊆ after.wins)
    (peer : Peer) (campaign : Campaign) (active : (before.cluster.nodes peer).campaign = some campaign)
    (voters : after.startingVoters peer = before.startingVoters peer)
    (log : (before.cluster.nodes peer).entries <+: (after.cluster.nodes peer).entries)
    (won : elected (after.startingVoters peer) campaign = true) : WinningLog after peer campaign := by
  obtain ⟨win, member, configuration, ballot, entries⟩ := known peer campaign active (voters ▸ won)
  exact ⟨win, kept member, configuration.trans voters.symm, ballot, entries.trans log⟩

private theorem Run.saveBallot_records_wins {run : Run} (known : SavedWins run) (peer : Peer) (node : Node)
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

private def Run.request (run : Run) (rules : Rules) (slot : Nat) (write : VoteWrite) : Option Run := do
  let .request voter request ← run.cluster.network[slot]? | none
  let configuration := (rules.membership (run.cluster.nodes voter)).configuration
  if !isVoter configuration voter || !isVoter configuration request.candidate then
    none
  else
    let cluster ← deliverVote run.cluster slot write
    some { run with cluster }

private theorem Run.request_result {run after : Run} {rules : Rules} {slot : Nat} {write : VoteWrite}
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

private theorem Run.reply_transition {run after : Run} {rules : Rules} {slot : Nat}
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

private theorem Run.reply_result {run after : Run} {rules : Rules} {slot : Nat}
    (taken : run.reply rules slot = some after) :
    ∃ grant, run.cluster.network[slot]? = some (.grant grant) ∧
      after = run.saveBallot grant.candidate (run.cluster.nodes grant.candidate)
        (receiveVoteReply (run.replica rules grant.candidate) ⟨grant.voter, grant.term, grant.term, true⟩) := by
  obtain ⟨grant, _, _, selected, _, saved⟩ := Run.reply_transition taken
  exact ⟨grant, selected, saved⟩

private theorem Run.candidate_waiting {run : Run} {rules : Rules} {peer configuration campaign}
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

private def Run.writeLocal (run : Run) (peer : Peer) (command : Nat) (next : ReplicaState) : Run :=
  let node := run.cluster.nodes peer
  let entries := node.entries ++ [⟨node.hard.term, command⟩]
  { run with cluster := run.cluster.recordProposal peer command { node with hard := next.hard, entries } }

private def Run.admitProposal (run : Run) (rules : Rules) (peer : Peer) (command : Nat) : Option Unit := do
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

private theorem Run.admitted_proposal_is_not_configuration {run : Run} {rules : Rules} {peer command result}
    (admitted : run.admitProposal rules peer command = some result) :
    (rules.decode command).configuration = none := by
  cases online : (run.cluster.nodes peer).online <;>
    cases decoded : rules.decode command <;> simp [Run.admitProposal, online, decoded, Command.configuration] at admitted ⊢

private def Run.propose (run : Run) (rules : Rules) (peer : Peer) (command : Nat) : Option Run := do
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

private def Run.planConfiguration (run : Run) (rules : Rules) (peer : Peer) (command : Nat)
    (change : MembershipChange) : Option ReplicaState := do
  if !run.canConfigure rules peer change then none else do
    let next ← appendMembership (run.replica rules peer) (UInt64.ofNat (run.cluster.nodes peer).committed) maxTerm change
    let expected ← activeMembership next
    if (rules.decode command).configuration = some expected.configuration then some next else none

private theorem Run.configurationPlan {run : Run} {rules : Rules} {peer : Peer} {command : Nat}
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

private def Run.stop (run : Run) (peer : Peer) : Run :=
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

private theorem Run.start_keeps_grants {run after : Run} {rules : Rules} {peer : Peer} {write : VoteWrite}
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

private theorem Run.request_history {run after : Run} {rules : Rules} {slot : Nat} {write : VoteWrite}
    (taken : run.request rules slot write = some after) :
    run.cluster.grants ⊆ after.cluster.grants ∧ after.wins = run.wins := by
  obtain ⟨_, delivered, rfl⟩ := Run.request_result taken
  exact ⟨deliverVote_keeps_grants delivered, rfl⟩

-- Only votes can add grant records. Only a self vote or a counted
-- reply can add a winner. These fields are independent of log edits.
private theorem step_other_history {rules : Rules} {before after : Run} {event : Event}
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

private theorem step_wins_suffix {rules : Rules} {before after : Run} {event : Event}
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

private theorem step_keeps_wins {rules : Rules} {before after : Run} {event : Event}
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


private theorem Run.start_packet_source {run after : Run} {rules : Rules} {peer write packet}
    (taken : run.start rules peer write = some after) (queued : packet ∈ after.cluster.network) :
    packet ∈ run.cluster.network ∨ ∃ voter request, packet = .request voter request := by
  cases online : (run.cluster.nodes peer).online with
  | false => simp [Run.start, online] at taken
  | true =>
    cases saved : writeCampaign (run.replica rules peer) rules.base (rules.slots (run.cluster.nodes peer))
        peer maxTerm write with
    | none => simp [Run.start, online, saved] at taken
    | some result =>
      cases live : result.live <;> simp [Run.start, online, saved, live] at taken <;> subst after <;>
        rcases List.mem_append.mp queued with new | old
      all_goals first | exact Or.inl old | (obtain ⟨flight, _, rfl⟩ := List.mem_map.mp new; exact Or.inr ⟨_, _, rfl⟩)

private inductive PacketSource (before after : Run) : Event → Message → Prop where
  | queued {event packet} : packet ∈ before.cluster.network → PacketSource before after event packet
  | request {peer write voter request} : PacketSource before after (.start peer write) (.request voter request)
  | grant {slot write grant} : after.cluster.network = .grant grant :: before.cluster.network →
      PacketSource before after (.request slot write) (.grant grant)
  | append {peer recipient prev count append} : after.cluster.network = .append append :: before.cluster.network →
      PacketSource before after (.send peer recipient prev count) (.append append)
  | acknowledged {slot append edit} : before.cluster.network[slot]? = some (.append append) →
      ((before.cluster.nodes append.recipient).planReceive append).2 = some edit →
      after = { before with cluster := before.cluster.handleAppend append } →
      PacketSource before after (.append slot) (.acknowledged append)

-- Only a successful append delivery can add a positive reply. A disk
-- failure may leave more records on disk without sending a reply.
private theorem packet_source {rules : Rules} {before after : Run} {event : Event} {packet : Message}
    (taken : step rules before event = some after) (queued : packet ∈ after.cluster.network) :
    PacketSource before after event packet := by
  cases event <;> simp only [step] at taken
  case start =>
    rcases Run.start_packet_source taken queued with old | ⟨_, _, rfl⟩
    · exact .queued old
    · exact .request
  case request =>
    obtain ⟨_, delivered, rfl⟩ := Run.request_result taken
    rcases deliverVote_network delivered with same | ⟨grant, sent⟩
    · exact .queued (same ▸ queued)
    · rw [sent] at queued
      rcases List.mem_cons.mp queued with rfl | old
      · exact .grant sent
      · exact .queued old
  case send peer recipient prev count =>
    cases role : (before.replica rules peer).role <;>
      cases made : (before.cluster.nodes peer).makeAppend peer recipient prev count <;>
      simp [Run.send, role, made] at taken
    obtain ⟨_, rfl⟩ := taken
    rcases List.mem_cons.mp queued with rfl | old
    · exact .append rfl
    · exact .queued old
  case append slot =>
    obtain ⟨cluster, delivered, rfl⟩ := Option.map_eq_some_iff.mp taken
    cases selected : before.cluster.network[slot]? with
    | none => simp [ClusterHistory.step, selected] at delivered
    | some message =>
      cases message with
      | append append =>
        cases online : (before.cluster.nodes append.recipient).online <;>
          simp [ClusterHistory.step, selected, online] at delivered
        subst cluster
        cases planned : ((before.cluster.nodes append.recipient).planReceive append).2 with
        | none => exact .queued (by simpa [Cluster.handleAppend, planned] using queued)
        | some edit =>
          simp [Cluster.handleAppend, planned] at queued
          rcases queued with rfl | old
          · exact .acknowledged selected planned rfl
          · exact .queued old
      | _ => simp [ClusterHistory.step, selected] at delivered
  all_goals apply PacketSource.queued
  case reply =>
    obtain ⟨_, _, rfl⟩ := Run.reply_result taken
    exact queued
  case propose peer command =>
    cases admitted : before.admitProposal rules peer command <;>
      cases assigned : appendLocal (before.replica rules peer) maxTerm <;>
      simp [Run.propose, admitted, assigned] at taken
    subst after
    exact queued
  case configure peer command change =>
    cases plan : before.planConfiguration rules peer command change <;> simp [Run.configure, plan] at taken
    subst after
    exact queued
  case failConfigure peer command change survives =>
    cases plan : before.planConfiguration rules peer command change <;> cases survives <;>
      simp [Run.configure, plan] at taken <;> subst after <;> exact queued
  case failAppend =>
    obtain ⟨cluster, failed, rfl⟩ := Option.map_eq_some_iff.mp taken
    obtain ⟨_, _, _, _, _, rfl⟩ := failAppend_result failed
    exact queued
  case count slot =>
    cases packet : before.cluster.network[slot]? with
    | none => simp [Run.count, packet] at taken
    | some message =>
      cases message with
      | acknowledged append =>
        cases role : (before.replica rules append.sender).role <;> simp [Run.count, packet, role] at taken
        rw [← taken.2] at queued
        exact queued
      | _ => simp [Run.count, packet] at taken
  case commit peer =>
    cases role : (before.replica rules peer).role <;> simp [Run.commit, role] at taken
    obtain ⟨_, rfl⟩ := taken
    split at queued <;> split at queued <;> exact queued
  case drop =>
    cases Option.some.inj taken
    exact List.mem_of_mem_eraseIdx queued
  case crash =>
    cases Option.some.inj taken
    exact queued
  case restart =>
    obtain ⟨cluster, reopened, rfl⟩ := Option.map_eq_some_iff.mp taken
    simp only [ClusterHistory.step] at reopened
    split at reopened
    · contradiction
    · cases Option.some.inj reopened
      exact queued

/-- A segment of a changing-voter run, in execution order. -/
inductive Continues (rules : Rules) (earlier : Run) : Run → Prop where
  | here : Continues rules earlier earlier
  | next {before after : Run} (prior : Continues rules earlier before) (event : Event)
      (taken : step rules before event = some after) : Continues rules earlier after

theorem Continues.reached {rules : Rules} {before after : Run} (later : Continues rules before after)
    (reached : Reached rules before) : Reached rules after := by
  induction later with
  | here => exact reached
  | next _ event taken prior => exact .next prior event taken

private theorem step_grants_subset {rules : Rules} {before after : Run} {event : Event}
    (taken : step rules before event = some after) : before.cluster.grants ⊆ after.cluster.grants := by
  by_cases start : ∃ peer write, event = .start peer write
  · obtain ⟨peer, write, rfl⟩ := start
    exact Run.start_keeps_grants taken
  by_cases request : ∃ slot write, event = .request slot write
  · obtain ⟨slot, write, rfl⟩ := request
    exact (Run.request_history taken).1
  by_cases reply : ∃ slot, event = .reply slot
  · obtain ⟨slot, rfl⟩ := reply
    obtain ⟨_, _, rfl⟩ := Run.reply_result taken
    exact List.Subset.refl _
  obtain ⟨same, _⟩ := step_other_history taken (fun p w h => start ⟨p, w, h⟩)
    (fun s w h => request ⟨s, w, h⟩) (fun s h => reply ⟨s, h⟩)
  exact same ▸ List.Subset.refl _

/-- A history segment never removes a vote from the durable vote ledger. -/
theorem Continues.grants_subset {rules : Rules} {before after : Run} (later : Continues rules before after) :
    before.cluster.grants ⊆ after.cluster.grants := by
  induction later with
  | here => exact List.Subset.refl _
  | next _ _ taken known => exact fun _ member => step_grants_subset taken (known member)

/-- Starting a campaign writes a later term and records its self vote.
This includes a campaign that immediately has its whole quorum. -/
theorem Run.synced_start_raises_term {rules : Rules} {before after : Run} {peer : Peer}
    (started : before.start rules peer .written = some after) :
    (before.cluster.nodes peer).hard.term < (after.cluster.nodes peer).hard.term ∧
      (⟨peer, (after.cluster.nodes peer).hard.term, peer⟩ : Grant) ∈ after.cluster.grants := by
  cases online : (before.cluster.nodes peer).online with
  | false => simp [Run.start, online] at started
  | true =>
    cases saved : writeCampaign (before.replica rules peer) rules.base (rules.slots (before.cluster.nodes peer))
        peer maxTerm .written with
    | none => simp [Run.start, online, saved] at started
    | some result =>
      obtain ⟨term, _⟩ := writeCampaign_disk saved
      cases running : result.live with
      | none =>
        simp [Run.start, online, saved, running] at started
        subst after
        simpa [Cluster.update] using term
      | some live =>
        obtain ⟨_, _, _, _, _, _, durable, _⟩ := writeCampaign_supports saved running
        simp [Run.start, online, saved, running] at started
        subst after
        simpa [Run.saveBallot, Cluster.update, durable] using term

/-- The same replica cannot start two campaigns in one term, including
when it lost packets, restarted, or changed voters between starts. -/
theorem Continues.later_start_raises_term {rules : Rules} {first before after next : Run} {peer : Peer}
    (started : step rules first (.start peer .written) = some before)
    (later : Continues rules before after) (reached : Reached rules after)
    (restarted : step rules after (.start peer .written) = some next) :
    (before.cluster.nodes peer).hard.term < (next.cluster.nodes peer).hard.term := by
  obtain ⟨_, saved⟩ := Run.synced_start_raises_term started
  have held := reached.grant_ledger.durable _ (later.grants_subset saved)
  have lower : (before.cluster.nodes peer).hard.term ≤ (after.cluster.nodes peer).hard.term := by
    rcases held with earlier | ⟨same, _⟩
    · exact UInt64.le_of_lt earlier
    · exact UInt64.le_of_eq same
  exact UInt64.lt_of_le_of_lt lower (Run.synced_start_raises_term restarted).1

/-- Follow any queued vote request back to the synced campaign that
put it in the queue. Later delivery, loss, and restart steps cannot
substitute a different log tip for this request. -/
theorem Reached.request_trace {rules : Rules} {run : Run} (reached : Reached rules run)
    {voter : Peer} {request : VoteRequest} (queued : Message.request voter request ∈ run.cluster.network) :
    ∃ before launched, Reached rules before ∧ Continues rules launched run ∧
      step rules before (.start request.candidate .written) = some launched ∧
      Message.request voter request ∉ before.cluster.network ∧
      Message.request voter request ∈ launched.cluster.network := by
  induction reached with
  | initial => simp at queued
  | next prior event taken ih =>
    rename_i before after
    by_cases old : Message.request voter request ∈ before.cluster.network
    · obtain ⟨beforeStart, launched, reachedStart, later, started, new, sent⟩ := ih old
      exact ⟨beforeStart, launched, reachedStart, Continues.next later event taken, started, new, sent⟩
    · cases packet_source taken queued with
      | queued earlier => exact (old earlier).elim
      | request =>
        obtain ⟨rfl, identity, _⟩ := Run.started_request_source taken queued old
        exact ⟨before, after, prior, .here, identity ▸ taken, old, queued⟩

private theorem Continues.keeps_self_vote {rules : Rules} {starting launched run : Run} {peer : Peer}
    (later : Continues rules launched run) (reached : Reached rules run)
    (started : step rules starting (.start peer .written) = some launched) :
    GrantHistory.Holds (run.cluster.nodes peer).hard ⟨peer, (launched.cluster.nodes peer).hard.term, peer⟩ := by
  obtain ⟨_, voted⟩ := Run.synced_start_raises_term started
  exact reached.grant_ledger.durable _ (later.grants_subset voted)

/-- A queued request has a self vote on disk. At its original term the
sender still records that vote. Otherwise the sender has moved on. -/
theorem Reached.request_has_self_vote {rules : Rules} {run : Run} (reached : Reached rules run)
    {voter : Peer} {request : VoteRequest} (queued : Message.request voter request ∈ run.cluster.network) :
    GrantHistory.Holds (run.cluster.nodes request.candidate).hard ⟨request.candidate, request.term, request.candidate⟩ := by
  obtain ⟨_, launched, _, later, started, fresh, sent⟩ := reached.request_trace queued
  obtain ⟨_, _, _, _, term, _, _, _, _⟩ := Run.started_request_source started sent fresh
  rw [term]
  exact later.keeps_self_vote reached started

/-- A new campaign has a greater term than any request the same replica
already sent. Delay or replay cannot give the new campaign an old vote. -/
theorem Reached.start_after_queued_request {rules : Rules} {run after : Run} (reached : Reached rules run)
    {voter : Peer} {request : VoteRequest} (queued : Message.request voter request ∈ run.cluster.network)
    (started : step rules run (.start request.candidate .written) = some after) :
    request.term < (after.cluster.nodes request.candidate).hard.term := by
  have raised := (Run.synced_start_raises_term started).1
  rcases reached.request_has_self_vote queued with earlier | ⟨same, _⟩
  · exact UInt64.lt_trans earlier raised
  · exact UInt64.lt_of_le_of_lt (UInt64.le_of_eq same) raised

/-- A new remote grant compares the voter's disk tip at delivery with
the candidate's disk tip at its synced campaign start. The two disks
need not have those tips at the same time. -/
theorem Reached.new_grant_compares_campaign_tip {rules : Rules} {voting after : Run}
    (reached : Reached rules voting) {slot write grant}
    (delivered : step rules voting (.request slot write) = some after)
    (sent : after.cluster.network = .grant grant :: voting.cluster.network) :
    ∃ starting launched request, Reached rules starting ∧ Continues rules launched voting ∧
      step rules starting (.start grant.candidate .written) = some launched ∧
      write = .written ∧ voting.cluster.network[slot]? = some (.request grant.voter request) ∧
      request.candidate = grant.candidate ∧ request.term = grant.term ∧
      (launched.cluster.nodes grant.candidate).hard.term = grant.term ∧
      (launched.cluster.nodes grant.candidate).hard.votedFor = some grant.candidate ∧
      request.lastLogTerm = (starting.cluster.nodes grant.candidate).hard.lastLogTerm ∧
      request.lastLogIndex = (starting.cluster.nodes grant.candidate).hard.lastLogIndex ∧
      logIsCurrent (voting.cluster.nodes grant.voter).hard request := by
  obtain ⟨_, taken, rfl⟩ := Run.request_result delivered
  obtain ⟨synced, ⟨request, selected, term, owner, current⟩, _, _, _⟩ := delivered_grant_was_synced taken sent
  obtain ⟨starting, launched, prior, continued, started, new, queued⟩ :=
    reached.request_trace (List.mem_of_getElem? selected)
  obtain ⟨_, _, _, _, selfTerm, selfVote, lastTerm, lastIndex, _⟩ := Run.started_request_source started queued new
  simp only [owner] at started selfTerm selfVote lastTerm lastIndex
  exact ⟨starting, launched, request, prior, continued, started, synced, selected, owner, term,
    selfTerm.symm.trans term, selfVote, lastTerm, lastIndex, current⟩

private theorem Run.writeLocal_disk_tip {run : Run} {writer : Peer} {command : Nat} {next : ReplicaState}
    (tips : ∀ peer, (run.cluster.nodes peer).HasDiskTip)
    (index : next.hard.lastLogIndex.toNat = (run.cluster.nodes writer).hard.lastLogIndex.toNat + 1)
    (term : next.hard.lastLogTerm = (run.cluster.nodes writer).hard.term) (peer : Peer) :
    ((run.writeLocal writer command next).cluster.nodes peer).HasDiskTip := by
  by_cases same : peer = writer
  · subst peer
    have tip := tips writer
    exact ⟨by simpa [Run.writeLocal, Cluster.recordProposal, Cluster.update, tip.index] using index,
      by simpa [Run.writeLocal, Cluster.recordProposal, Cluster.update, List.getLastD_concat] using term⟩
  · simpa [Run.writeLocal, Cluster.recordProposal, Cluster.update, same] using tips peer

private theorem Run.propose_keeps_disk_tip {run after : Run} {rules : Rules} {writer : Peer} {command : Nat}
    (tips : ∀ peer, (run.cluster.nodes peer).HasDiskTip)
    (taken : run.propose rules writer command = some after) (peer : Peer) :
    (after.cluster.nodes peer).HasDiskTip := by
  cases admitted : run.admitProposal rules writer command with
  | none => simp [Run.propose, admitted] at taken
  | some _ =>
    cases assigned : appendLocal (run.replica rules writer) maxTerm with
    | none => simp [Run.propose, admitted, assigned] at taken
    | some next =>
      simp [Run.propose, admitted, assigned] at taken
      subst after
      obtain ⟨index, term, _, _, _⟩ := appendLocal_extends _ _ _ assigned
      exact Run.writeLocal_disk_tip tips (by simpa using index) (by simpa using term) peer

/-- One configuration record moves the disk tip forward by one entry.
A failed write leaves the tip at the last record that survives. -/
theorem Run.configure_keeps_disk_tip {run after : Run} {rules : Rules} {writer : Peer} {command : Nat}
    {change : MembershipChange} {result : MembershipLog.MembershipWrite}
    (tips : ∀ peer, (run.cluster.nodes peer).HasDiskTip)
    (taken : run.configure rules writer command change result = some after) (peer : Peer) :
    (after.cluster.nodes peer).HasDiskTip := by
  cases plan : run.planConfiguration rules writer command change with
  | none => simp [Run.configure, plan] at taken
  | some next =>
    obtain ⟨appended, _, _⟩ := Run.configurationPlan plan
    obtain ⟨index, term, _, _⟩ := appendMembership_extends_log appended
    have written := Run.writeLocal_disk_tip (command := command) tips (by simpa using index) (by simpa using term)
    cases result with
    | synced =>
      simp [Run.configure, plan] at taken
      subst after
      exact written peer
    | failed survives =>
      cases survives <;> simp [Run.configure, plan] at taken <;> subst after
      · by_cases same : peer = writer <;> simpa [Run.stop, Cluster.update, Node.afterCrash, same] using tips peer
      · by_cases same : peer = writer <;> simpa [Run.stop, Cluster.update, Node.afterCrash, same] using written peer

/-- Local entries and configuration records keep the tip that a later
campaign will compare with its voters' logs. -/
theorem step_local_write_keeps_disk_tip {rules : Rules} {before after : Run} {event : Event}
    (write : match event with | .propose .. | .configure .. | .failConfigure .. => True | _ => False)
    (tips : ∀ peer, (before.cluster.nodes peer).HasDiskTip)
    (taken : step rules before event = some after) (peer : Peer) :
    (after.cluster.nodes peer).HasDiskTip := by
  cases event <;> simp at write <;> simp only [step] at taken
  case propose => exact Run.propose_keeps_disk_tip tips taken peer
  case configure => exact Run.configure_keeps_disk_tip tips taken peer
  case failConfigure => exact Run.configure_keeps_disk_tip tips taken peer

private theorem Run.start_keeps_disk_log {rules : Rules} {before after : Run} {peer write}
    (started : before.start rules peer write = some after) (id : Peer) :
    (after.cluster.nodes id).diskLog = (before.cluster.nodes id).diskLog := by
  cases online : (before.cluster.nodes peer).online with
  | false => simp [Run.start, online] at started
  | true =>
    cases saved : writeCampaign (before.replica rules peer) rules.base (rules.slots (before.cluster.nodes peer))
        peer maxTerm write with
    | none => simp [Run.start, online, saved] at started
    | some result =>
      obtain ⟨index, term⟩ := writeCampaign_keeps_tip saved
      cases running : result.live with
      | none =>
        simp [Run.start, online, saved, running] at started
        subst after
        by_cases same : id = peer <;> simp [Cluster.update, Node.afterCrash, Node.diskLog, same, index, term]
      | some live =>
        obtain ⟨synced, _, _, _, _, _, durable, _⟩ := writeCampaign_supports saved running
        subst write
        simp [Run.start, online, saved, running] at started
        subst after
        by_cases same : id = peer <;> simp [Run.saveBallot, Cluster.update, Node.diskLog, same, durable, index, term]

/-- Campaign steps write or count votes without changing any replica's
records or log tip. The same is true for a failed write that stops its
replica. -/
theorem step_vote_keeps_disk_log {rules : Rules} {before after : Run} {event : Event}
    (vote : match event with | .start .. | .request .. | .reply .. => True | _ => False)
    (taken : step rules before event = some after) (peer : Peer) :
    (after.cluster.nodes peer).diskLog = (before.cluster.nodes peer).diskLog := by
  cases event <;> simp at vote
  case start => exact Run.start_keeps_disk_log taken peer
  case request =>
    obtain ⟨_, delivered, rfl⟩ := Run.request_result taken
    exact deliverVote_keeps_disk_log delivered peer
  case reply =>
    obtain ⟨grant, _, rfl⟩ := Run.reply_result taken
    obtain ⟨index, term⟩ := receiveVoteReply_keeps_log_tip (before.replica rules grant.candidate)
      ⟨grant.voter, grant.term, grant.term, true⟩
    by_cases same : peer = grant.candidate <;> simp [Run.saveBallot, Cluster.update, Node.diskLog, same, index, term]

private theorem disk_tip_of_same_log {after before : Node} (tip : before.HasDiskTip)
    (same : after.diskLog = before.diskLog) : after.HasDiskTip := by
  simp only [Node.diskLog, Prod.mk.injEq] at same
  exact ⟨by simpa only [same.1, same.2.2] using tip.index, by simpa only [same.1, same.2.1] using tip.term⟩

private theorem step_keeps_log_tips {rules : Rules} {before after : Run} {event : Event}
    (tips : LogTips before.cluster) (taken : step rules before event = some after) : LogTips after.cluster := by
  cases event
  case start =>
    refine ⟨fun id => disk_tip_of_same_log (tips.disk id) (Run.start_keeps_disk_log taken id), ?_⟩
    intro append queued
    rcases Run.start_packet_source taken queued with old | ⟨_, _, impossible⟩
    · exact tips.queued append old
    · cases impossible
  case request =>
    obtain ⟨_, delivered, rfl⟩ := Run.request_result taken
    exact ⟨fun id => disk_tip_of_same_log (tips.disk id) (deliverVote_keeps_disk_log delivered id),
      fun append queued => tips.queued append (deliverVote_packet_source delivered (by simp) queued)⟩
  case reply =>
    have disk := step_vote_keeps_disk_log trivial taken
    obtain ⟨_, _, rfl⟩ := Run.reply_result taken
    exact ⟨fun id => disk_tip_of_same_log (tips.disk id) (disk id), tips.queued⟩
  case propose peer command =>
    have disk := Run.propose_keeps_disk_tip tips.disk taken
    cases admitted : before.admitProposal rules peer command <;>
      cases assigned : appendLocal (before.replica rules peer) maxTerm <;>
      simp [step, Run.propose, admitted, assigned] at taken
    subst after
    exact ⟨disk, tips.queued⟩
  case configure peer command change =>
    have disk := step_local_write_keeps_disk_tip trivial tips.disk taken
    cases plan : before.planConfiguration rules peer command change <;> simp [step, Run.configure, plan] at taken
    subst after
    exact ⟨disk, tips.queued⟩
  case failConfigure peer command change survives =>
    have disk := step_local_write_keeps_disk_tip trivial tips.disk taken
    cases plan : before.planConfiguration rules peer command change <;> cases survives <;>
      simp [step, Run.configure, plan] at taken <;> subst after <;> exact ⟨disk, tips.queued⟩
  case send peer recipient prev count =>
    cases role : (before.replica rules peer).role <;>
      cases packet : (before.cluster.nodes peer).makeAppend peer recipient prev count <;>
      simp [step, Run.send, role, packet] at taken
    obtain ⟨_, rfl⟩ := taken
    refine ⟨tips.disk, ?_⟩
    intro append queued
    rcases List.mem_cons.mp queued with new | old
    · cases Message.append.inj new
      exact Nat.lt_of_le_of_lt (append_through_le_length packet) ((tips.disk peer).index ▸ UInt64.toNat_lt _)
    · exact tips.queued append old
  case count slot =>
    cases packet : before.cluster.network[slot]? with
    | none => simp [step, Run.count, packet] at taken
    | some message =>
      cases message with
      | acknowledged append =>
        cases role : (before.replica rules append.sender).role <;> simp [step, Run.count, packet, role] at taken
        obtain ⟨_, rfl⟩ := taken
        refine ⟨?_, tips.queued⟩
        intro id
        by_cases same : id = append.sender <;> simpa [Cluster.update, Node.recordMatch, same] using tips.disk id
      | _ => simp [step, Run.count, packet] at taken
  case commit peer =>
    cases role : (before.replica rules peer).role <;> simp [step, Run.commit, role] at taken
    obtain ⟨_, rfl⟩ := taken
    split <;> split <;> refine ⟨?_, tips.queued⟩ <;> intro id <;> by_cases same : id = peer <;>
      simpa [Cluster.recordCommit, Cluster.update, same] using tips.disk id
  case append | restart =>
    obtain ⟨_, advanced, rfl⟩ := Option.map_eq_some_iff.mp taken
    exact tips.step (step_facts advanced)
  case drop slot =>
    cases Option.some.inj taken
    exact tips.step (.drop (voters := []) slot)
  case crash peer =>
    cases Option.some.inj taken
    exact tips.step (.crash (voters := []) peer)
  case failAppend =>
    obtain ⟨_, failed, rfl⟩ := Option.map_eq_some_iff.mp taken
    exact tips.failed_append failed

/-- The index and term used in a campaign are those of the last disk
record. This remains true through replay, partial writes, and restart. -/
theorem Reached.disk_tip {rules : Rules} {run : Run} (reached : Reached rules run) (peer : Peer) :
    (run.cluster.nodes peer).HasDiskTip := by
  have tips : LogTips run.cluster := by
    induction reached with
    | initial => exact LogTips.initial
    | next _ _ taken ih => exact step_keeps_log_tips ih taken
  exact tips.disk peer

/-- The last record of the candidate's campaign log is at least as
current as the last record on the voter's disk when it grants the vote. -/
theorem Reached.new_grant_compares_records {rules : Rules} {voting after : Run}
    (reached : Reached rules voting) {slot write grant}
    (delivered : step rules voting (.request slot write) = some after)
    (sent : after.cluster.network = .grant grant :: voting.cluster.network) :
    ∃ starting launched, Reached rules starting ∧ Continues rules launched voting ∧
      step rules starting (.start grant.candidate .written) = some launched ∧
      (launched.cluster.nodes grant.candidate).hard.term = grant.term ∧
      LogAtLeastAsCurrent (starting.cluster.nodes grant.candidate).entries (voting.cluster.nodes grant.voter).entries := by
  obtain ⟨starting, launched, _, prior, later, started, _, _, _, _, term, _, tipTerm, tipIndex, current⟩ :=
    reached.new_grant_compares_campaign_tip delivered sent
  exact ⟨starting, launched, prior, later, started, term,
    (logIsCurrent_compares_records (prior.disk_tip grant.candidate) (reached.disk_tip grant.voter) tipTerm tipIndex).mp current⟩

private theorem Run.start_grant_on_disk {rules : Rules} {before after : Run} {peer write grant}
    (taken : before.start rules peer write = some after)
    (recorded : grant ∈ after.cluster.grants) (new : grant ∉ before.cluster.grants) :
    grant.candidate = peer ∧ grant.voter = grant.candidate ∧ (after.cluster.nodes grant.voter).hard.term = grant.term := by
  cases online : (before.cluster.nodes peer).online with
  | false => simp [Run.start, online] at taken
  | true =>
    cases saved : writeCampaign (before.replica rules peer) rules.base (rules.slots (before.cluster.nodes peer))
        peer maxTerm write with
    | none => simp [Run.start, online, saved] at taken
    | some result =>
      cases running : result.live with
      | none =>
        cases write <;> simp [Run.start, online, saved, running] at taken <;> subst after
        all_goals
          first
          | exact (new recorded).elim
          | cases (List.mem_cons.mp recorded).resolve_right new
            exact ⟨rfl, rfl, by simp [Cluster.update]⟩
      | some live =>
        obtain ⟨rfl, _, _, _, _, _, hard, _⟩ := writeCampaign_supports saved running
        simp [Run.start, online, saved, running] at taken
        subst after
        cases (List.mem_cons.mp recorded).resolve_right new
        exact ⟨rfl, rfl, by simp [Run.saveBallot, Cluster.update, hard]⟩

private theorem vote_step_at_grant {rules : Rules} {before after : Run} {event : Event} {grant : Grant}
    (taken : step rules before event = some after)
    (recorded : grant ∈ after.cluster.grants) (missing : grant ∉ before.cluster.grants) :
    (after.cluster.nodes grant.voter).hard.term = grant.term ∧
      (after.cluster.nodes grant.voter).entries = (before.cluster.nodes grant.voter).entries := by
  by_cases start : ∃ peer write, event = .start peer write
  · obtain ⟨peer, write, rfl⟩ := start
    exact ⟨(Run.start_grant_on_disk taken recorded missing).2.2,
      congrArg Prod.fst (Run.start_keeps_disk_log taken grant.voter)⟩
  by_cases request : ∃ slot write, event = .request slot write
  · obtain ⟨slot, write, rfl⟩ := request
    obtain ⟨_, delivered, rfl⟩ := Run.request_result taken
    exact ⟨(deliverVote_new_grant delivered recorded missing).2.1,
      congrArg Prod.fst (deliverVote_keeps_disk_log delivered grant.voter)⟩
  by_cases reply : ∃ slot, event = .reply slot
  · obtain ⟨slot, rfl⟩ := reply
    obtain ⟨_, _, rfl⟩ := Run.reply_result taken
    exact (missing recorded).elim
  have unchanged := (step_other_history taken (fun p w h => start ⟨p, w, h⟩)
    (fun s w h => request ⟨s, w, h⟩) (fun s h => reply ⟨s, h⟩)).1
  exact (missing (unchanged ▸ recorded)).elim

private theorem step_remote_grant_request {rules : Rules} {before after : Run} {event grant}
    (taken : step rules before event = some after) (remote : grant.voter ≠ grant.candidate)
    (missing : grant ∉ before.cluster.grants) (recorded : grant ∈ after.cluster.grants) :
    ∃ slot write request, event = .request slot write ∧ after.cluster.grants = grant :: before.cluster.grants ∧
      before.cluster.network[slot]? = some (.request grant.voter request) ∧ request.candidate = grant.candidate ∧
      request.term = grant.term ∧ logIsCurrent (before.cluster.nodes grant.voter).hard request := by
  by_cases start : ∃ peer write, event = .start peer write
  · obtain ⟨peer, write, rfl⟩ := start
    exact (remote (Run.start_grant_on_disk taken recorded missing).2.1).elim
  by_cases reply : ∃ slot, event = .reply slot
  · obtain ⟨slot, rfl⟩ := reply
    obtain ⟨_, _, rfl⟩ := Run.reply_result taken
    exact (missing recorded).elim
  by_cases request : ∃ slot write, event = .request slot write
  · obtain ⟨slot, write, rfl⟩ := request
    obtain ⟨_, delivered, rfl⟩ := Run.request_result taken
    obtain ⟨added, _, queued, selected, term, owner, current⟩ := deliverVote_new_grant delivered recorded missing
    exact ⟨slot, write, queued, rfl, added, selected, owner, term, current⟩
  exact (missing ((step_other_history taken (fun p w h => start ⟨p, w, h⟩)
    (fun s w h => request ⟨s, w, h⟩) (fun s h => reply ⟨s, h⟩)).1 ▸ recorded)).elim

/-- A recorded remote grant came from a request delivery. Its comparison
survives loss of both packets and a vote write that stopped the voter. -/
theorem Reached.remote_grant_compares_records {rules : Rules} {run : Run} (reached : Reached rules run)
    {grant : Grant} (recorded : grant ∈ run.cluster.grants) (remote : grant.voter ≠ grant.candidate) :
    ∃ starting launched voting delivered slot write, Reached rules starting ∧ Reached rules voting ∧
      Continues rules launched voting ∧ Continues rules delivered run ∧
      step rules starting (.start grant.candidate .written) = some launched ∧
      (launched.cluster.nodes grant.candidate).hard.term = grant.term ∧
      step rules voting (.request slot write) = some delivered ∧
      delivered.cluster.grants = grant :: voting.cluster.grants ∧
      LogAtLeastAsCurrent (starting.cluster.nodes grant.candidate).entries (voting.cluster.nodes grant.voter).entries := by
  induction reached with
  | initial => simp at recorded
  | @next before after prior event taken ih =>
    by_cases old : grant ∈ before.cluster.grants
    · obtain ⟨starting, launched, voting, delivered, slot, write, atStart, atVote, toVote, later, started, term,
        deliveredAt, added, compared⟩ := ih old
      exact ⟨starting, launched, voting, delivered, slot, write, atStart, atVote, toVote, .next later event taken,
        started, term, deliveredAt, added, compared⟩
    obtain ⟨slot, write, request, rfl, added, selected, owner, term, current⟩ :=
      step_remote_grant_request taken remote old recorded
    obtain ⟨starting, launched, atStart, toVote, started, fresh, queued⟩ :=
      prior.request_trace (List.mem_of_getElem? selected)
    obtain ⟨_, _, _, _, selfTerm, _, tipTerm, tipIndex, _⟩ := Run.started_request_source started queued fresh
    simp only [owner] at started selfTerm tipTerm tipIndex
    have compared :=
      (logIsCurrent_compares_records (atStart.disk_tip grant.candidate) (prior.disk_tip grant.voter) tipTerm tipIndex).mp current
    exact ⟨starting, launched, before, after, slot, write, atStart, prior, toVote, .here, started,
      selfTerm.symm.trans term, taken, added, compared⟩

/-- Trace a queued grant to the request delivery that synced it. A grant
can stay in flight after the voter or candidate changes its log. -/
theorem Reached.grant_trace {rules : Rules} {run : Run} (reached : Reached rules run)
    {grant : Grant} (queued : Message.grant grant ∈ run.cluster.network) :
    ∃ voting delivered slot, Reached rules voting ∧ Continues rules delivered run ∧
      step rules voting (.request slot .written) = some delivered ∧
      delivered.cluster.network = .grant grant :: voting.cluster.network := by
  induction reached with
  | initial => simp at queued
  | next prior event taken ih =>
    cases packet_source taken queued with
    | queued old =>
      obtain ⟨voting, delivered, slot, reached, later, voted, sent⟩ := ih old
      exact ⟨voting, delivered, slot, reached, .next later event taken, voted, sent⟩
    | @grant slot write _ sent =>
      have synced : write = .written := by
        obtain ⟨_, delivered, eq⟩ := Run.request_result taken
        exact (delivered_grant_was_synced delivered ((congrArg (·.cluster.network) eq).symm.trans sent)).1
      exact ⟨_, _, slot, prior, .here, synced ▸ taken, sent⟩

/-- A grant still on the wire certifies the two logs compared before
that grant was sent. Those logs can differ from the current disks. -/
theorem Reached.queued_grant_compares_records {rules : Rules} {run : Run} (reached : Reached rules run)
    {grant : Grant} (queued : Message.grant grant ∈ run.cluster.network) :
    ∃ starting launched voting delivered slot, Reached rules starting ∧ Reached rules voting ∧
      Continues rules launched voting ∧ Continues rules delivered run ∧
      step rules starting (.start grant.candidate .written) = some launched ∧
      (launched.cluster.nodes grant.candidate).hard.term = grant.term ∧
      step rules voting (.request slot .written) = some delivered ∧
      LogAtLeastAsCurrent (starting.cluster.nodes grant.candidate).entries (voting.cluster.nodes grant.voter).entries := by
  obtain ⟨voting, delivered, slot, prior, later, voted, sent⟩ := reached.grant_trace queued
  obtain ⟨starting, launched, startReached, heard, started, term, compared⟩ :=
    prior.new_grant_compares_records voted sent
  exact ⟨starting, launched, voting, delivered, slot, startReached, prior, heard, later, started, term, voted, compared⟩

/-- A delayed remote grant also refers to a synced campaign on its
candidate. The request that led to it may already be gone. -/
theorem Reached.grant_has_self_vote {rules : Rules} {run : Run} (reached : Reached rules run)
    {grant : Grant} (queued : Message.grant grant ∈ run.cluster.network) :
    GrantHistory.Holds (run.cluster.nodes grant.candidate).hard ⟨grant.candidate, grant.term, grant.candidate⟩ := by
  obtain ⟨_, launched, _, _, _, _, _, toVote, toRun, started, term, voted, _⟩ :=
    reached.queued_grant_compares_records queued
  have self := (Continues.next toVote _ voted).grants_subset (Run.synced_start_raises_term started).2
  rw [← term]
  exact reached.grant_ledger.durable _ (toRun.grants_subset self)

/-- A new win on a reply uses a grant for that winner and term. The
reply leads back to the logs used before the voter granted it. -/
theorem Reached.reply_win_compares_records {rules : Rules} {run after : Run} (reached : Reached rules run)
    {slot : Nat} {win : Win} (taken : step rules run (.reply slot) = some after)
    (recorded : win ∈ after.wins) (new : win ∉ run.wins) :
    ∃ grant starting launched voting delivered, run.cluster.network[slot]? = some (.grant grant) ∧
      grant.candidate = win.campaign.candidate ∧ grant.term = win.campaign.term ∧ grant.voter ∈ win.campaign.votes ∧
      Reached rules starting ∧ Reached rules voting ∧ Continues rules launched voting ∧ Continues rules delivered run ∧
      step rules starting (.start grant.candidate .written) = some launched ∧
      (launched.cluster.nodes grant.candidate).hard.term = win.campaign.term ∧
      LogAtLeastAsCurrent (starting.cluster.nodes grant.candidate).entries (voting.cluster.nodes grant.voter).entries := by
  obtain ⟨grant, queued, _, candidate, _, term, vote, _, _, _⟩ :=
    Run.reply_win_source reached.grant_ledger taken recorded new
  obtain ⟨starting, launched, voting, delivered, _, prior, heard, toVote, toReply, started, campaignTerm, _, compared⟩ :=
    reached.queued_grant_compares_records (List.mem_of_getElem? queued)
  exact ⟨grant, starting, launched, voting, delivered, queued, candidate.symm, term, vote, prior, heard, toVote,
    toReply, started, campaignTerm.trans term, compared⟩

/-- An active ballot uses the term that its replica has on disk. -/
def Run.BallotsAtTerm (run : Run) : Prop :=
  ∀ peer campaign, (run.cluster.nodes peer).campaign = some campaign → campaign.term = (run.cluster.nodes peer).hard.term

private theorem Run.start_keeps_ballots_at_term {rules : Rules} {before after : Run} {peer write}
    (known : before.BallotsAtTerm) (started : before.start rules peer write = some after) : after.BallotsAtTerm := by
  cases online : (before.cluster.nodes peer).online with
  | false => simp [Run.start, online] at started
  | true =>
    cases saved : writeCampaign (before.replica rules peer) rules.base (rules.slots (before.cluster.nodes peer))
        peer maxTerm write with
    | none => simp [Run.start, online, saved] at started
    | some result =>
      cases running : result.live with
      | none =>
        simp [Run.start, online, saved, running] at started
        subst after
        intro id campaign active
        by_cases same : id = peer
        · simp [Cluster.update, Node.afterCrash, same] at active
        · exact (by simpa [Cluster.update, same] using known id campaign (by simpa [Cluster.update, same] using active))
      | some live =>
        obtain ⟨synced, first, ballot, term, _, _, durable, _⟩ := writeCampaign_supports saved running
        subst write
        simp [Run.start, online, saved, running] at started
        subst after
        intro id campaign active
        by_cases same : id = peer
        · subst id
          simp [Run.saveBallot, Cluster.update, ballot] at active
          subst campaign
          simpa [Run.saveBallot, Cluster.update, durable] using term.symm
        · simpa [Run.saveBallot, Cluster.update, same] using
            known id campaign (by simpa [Run.saveBallot, Cluster.update, same] using active)

private theorem Run.reply_keeps_ballots_at_term {rules : Rules} {before after : Run} {slot : Nat}
    (known : before.BallotsAtTerm) (taken : before.reply rules slot = some after) : after.BallotsAtTerm := by
  obtain ⟨grant, _, rfl⟩ := Run.reply_result taken
  intro id campaign active
  by_cases same : id = grant.candidate
  · subst id
    simp [Run.saveBallot, Cluster.update] at active ⊢
    obtain ⟨_, counted⟩ := active
    apply receiveVoteReply_ballot_term _ counted
    intro priorVoters prior live
    rw [Run.replica_hard]
    apply known grant.candidate prior
    have projected := congrArg (Option.map Prod.snd) live
    simpa [Run.replica_ballot, Option.map_map, Function.comp_def] using projected
  · simpa [Run.saveBallot, Cluster.update, same] using
      known id campaign (by simpa [Run.saveBallot, Cluster.update, same] using active)

private theorem Run.BallotsAtTerm.update {before : Run} (known : before.BallotsAtTerm)
    {peer : Peer} {next : Node}
    (kept : ∀ campaign, next.campaign = some campaign →
      (before.cluster.nodes peer).campaign = some campaign ∧ next.hard.term = (before.cluster.nodes peer).hard.term) :
    ({ before with cluster := before.cluster.update peer next } : Run).BallotsAtTerm := by
  intro id campaign active
  by_cases same : id = peer
  · subst id
    have ⟨prior, term⟩ := kept campaign (by simpa [Cluster.update] using active)
    simpa [Cluster.update] using (known peer campaign prior).trans term.symm
  · simpa [Cluster.update, same] using known id campaign (by simpa [Cluster.update, same] using active)

private theorem Run.BallotsAtTerm.writeLocal {before : Run} (known : before.BallotsAtTerm)
    {peer command next} (term : next.hard.term = (before.cluster.nodes peer).hard.term) :
    (before.writeLocal peer command next).BallotsAtTerm :=
  known.update (fun _ active => ⟨active, term⟩)

private theorem Run.BallotsAtTerm.stop {before : Run} (known : before.BallotsAtTerm) (peer : Peer) :
    (before.stop peer).BallotsAtTerm :=
  known.update (by simp [Node.afterCrash])

private theorem Run.propose_keeps_ballots_at_term {rules : Rules} {before after : Run} {peer command}
    (known : before.BallotsAtTerm) (taken : before.propose rules peer command = some after) : after.BallotsAtTerm := by
  cases admitted : before.admitProposal rules peer command with
  | none => simp [Run.propose, admitted] at taken
  | some _ =>
    cases assigned : appendLocal (before.replica rules peer) maxTerm with
    | none => simp [Run.propose, admitted, assigned] at taken
    | some next =>
      simp [Run.propose, admitted, assigned] at taken
      subst after
      obtain ⟨_, _, term, _, _⟩ := appendLocal_extends _ _ _ assigned
      exact known.writeLocal (by simpa only [Run.replica_hard] using term)

private theorem Run.configure_keeps_ballots_at_term {rules : Rules} {before after : Run} {peer command change result}
    (known : before.BallotsAtTerm) (taken : before.configure rules peer command change result = some after) :
    after.BallotsAtTerm := by
  cases plan : before.planConfiguration rules peer command change with
  | none => simp [Run.configure, plan] at taken
  | some next =>
    obtain ⟨appended, _, _⟩ := Run.configurationPlan plan
    have term := (appendMembership_preserves_vote appended).1
    have written := known.writeLocal (command := command) (by simpa only [Run.replica_hard] using term)
    cases result with
    | synced =>
      simp [Run.configure, plan] at taken
      exact taken ▸ written
    | failed survives =>
      cases survives <;> simp [Run.configure, plan] at taken <;> subst after
      · exact known.stop peer
      · exact written.stop peer

private theorem Run.commit_keeps_ballots_at_term {rules : Rules} {before after : Run} {peer}
    (known : before.BallotsAtTerm) (taken : before.commit rules peer = some after) : after.BallotsAtTerm := by
  unfold Run.commit at taken
  dsimp only at taken
  split at taken
  · split at taken
    · contradiction
    · cases Option.some.inj taken
      generalize commitAsLeader (before.replica rules peer) ((before.cluster.nodes peer).commitMatches peer)
        (before.cluster.nodes peer).committed (before.cluster.nodes peer).indexedTerms = index
      let committed := if (before.cluster.nodes peer).committed < index then before.cluster.recordCommit peer index else before.cluster
      have saved : ({ before with cluster := committed } : Run).BallotsAtTerm := by
        unfold committed
        split
        · exact known.update (fun _ active => ⟨active, rfl⟩)
        · exact known
      change ({ before with cluster := match (membershipCommitted (before.replica rules peer) index).role with
        | .follower => committed.update peer { committed.nodes peer with campaign := none, matchIndex := fun _ => 0 }
        | _ => committed } : Run).BallotsAtTerm
      split
      · exact saved.update (by simp)
      · exact saved
  · contradiction

private theorem step_keeps_ballots_at_term {rules : Rules} {before after : Run} {event : Event}
    (known : before.BallotsAtTerm) (taken : step rules before event = some after) : after.BallotsAtTerm := by
  cases event <;> simp only [step] at taken
  case start => exact Run.start_keeps_ballots_at_term known taken
  case request =>
    obtain ⟨_, delivered, rfl⟩ := Run.request_result taken
    intro peer campaign active
    obtain ⟨prior, term, _⟩ := deliverVote_keeps_active_campaign delivered active
    exact (known peer campaign prior).trans term.symm
  case reply => exact Run.reply_keeps_ballots_at_term known taken
  case propose => exact Run.propose_keeps_ballots_at_term known taken
  case configure | failConfigure => exact Run.configure_keeps_ballots_at_term known taken
  case send peer recipient prev count =>
    cases role : (before.replica rules peer).role with
    | follower => simp [Run.send, role] at taken
    | candidate _ _ => simp [Run.send, role] at taken
    | leader _ _ _ =>
      cases packet : (before.cluster.nodes peer).makeAppend peer recipient prev count with
      | none => simp [Run.send, role, packet] at taken
      | some append =>
        simp [Run.send, role, packet] at taken
        obtain ⟨_, rfl⟩ := taken
        exact known
  case append slot =>
    obtain ⟨cluster, sent, rfl⟩ := Option.map_eq_some_iff.mp taken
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
          let node := before.cluster.nodes append.recipient
          exact known.update (fun campaign active => ⟨node.receiveAppend_campaign append campaign active,
            congrArg State.term (node.receiveAppend_campaign_keeps_log append campaign active).1⟩)
      | _ => simp [ClusterHistory.step, packet] at sent
  case failAppend =>
    obtain ⟨_, failed, rfl⟩ := Option.map_eq_some_iff.mp taken
    obtain ⟨_, _, _, _, stopped, rfl⟩ := failAppend_result failed
    exact known.update (by simp [failed_append_ends_campaign stopped])
  case count slot =>
    cases packet : before.cluster.network[slot]? with
    | none => simp [Run.count, packet] at taken
    | some message =>
      cases message with
      | acknowledged append =>
        cases role : (before.replica rules append.sender).role with
        | follower => simp [Run.count, packet, role] at taken
        | candidate _ _ => simp [Run.count, packet, role] at taken
        | leader _ _ _ =>
          simp [Run.count, packet, role] at taken
          obtain ⟨_, rfl⟩ := taken
          exact known.update (fun _ active => ⟨active, rfl⟩)
      | _ => simp [Run.count, packet] at taken
  case commit => exact Run.commit_keeps_ballots_at_term known taken
  case drop => exact (Option.some.inj taken) ▸ known
  case crash peer => exact (Option.some.inj taken) ▸ known.stop peer
  case restart peer =>
    obtain ⟨_, reopened, rfl⟩ := Option.map_eq_some_iff.mp taken
    simp only [ClusterHistory.step] at reopened
    split at reopened
    · contradiction
    · cases Option.some.inj reopened
      exact known.update (fun _ active => ⟨active, rfl⟩)

/-- Every live ballot still names the term on disk. Log writes,
replication and recovery cannot move a ballot to another term. -/
theorem Reached.ballots_at_term {rules : Rules} {run : Run} (reached : Reached rules run) : run.BallotsAtTerm := by
  induction reached with
  | initial => simp [Run.BallotsAtTerm]
  | next _ _ taken ih => exact step_keeps_ballots_at_term ih taken

private theorem Run.start_progress {rules : Rules} {before after : Run} {peer write}
    (taken : before.start rules peer write = some after) (id : Peer) :
    Progress (before.cluster.nodes id) (after.cluster.nodes id) := by
  cases online : (before.cluster.nodes peer).online with
  | false => simp [Run.start, online] at taken
  | true =>
    cases saved : writeCampaign (before.replica rules peer) rules.base (rules.slots (before.cluster.nodes peer))
        peer maxTerm write with
    | none => simp [Run.start, online, saved] at taken
    | some result =>
      have durable : (before.cluster.nodes peer).hard.term ≤ result.durable.term := by
        have disk := writeCampaign_disk saved
        cases write
        · simpa only [Run.replica_hard] using UInt64.le_of_lt disk.1
        · rw [disk, Run.replica_hard]
          exact UInt64.le_refl _
        · simpa only [Run.replica_hard] using UInt64.le_of_lt disk.1
      cases running : result.live with
      | none =>
        simp [Run.start, online, saved, running] at taken
        subst after
        apply progress_update
        exact ⟨durable, by simp [Node.afterCrash]⟩
      | some live =>
        obtain ⟨synced, _, _, _, _, _, hard, _⟩ := writeCampaign_supports saved running
        subst write
        simp [Run.start, online, saved, running] at taken
        subst after
        have raised := (writeCampaign_disk saved).1
        simp only [Run.replica_hard] at raised
        apply progress_update
        refine ⟨by simpa [hard] using durable, ?_⟩
        intro same
        exact (UInt64.ne_of_lt raised (by simpa [hard] using same.symm)).elim

private theorem Run.writeLocal_progress {before : Run} {peer command next}
    (term : next.hard.term = (before.cluster.nodes peer).hard.term) (id : Peer) :
    Progress (before.cluster.nodes id) ((before.writeLocal peer command next).cluster.nodes id) := by
  apply progress_update
  refine ⟨?_, ?_⟩
  · change (before.cluster.nodes peer).hard.term ≤ next.hard.term
    exact term ▸ UInt64.le_refl _
  · intro _ campaign active
    have prior : (before.cluster.nodes peer).campaign = some campaign := active
    exact ⟨by simp [prior], List.prefix_append _ _⟩

private theorem Run.stop_progress (before : Run) (peer id : Peer) :
    Progress (before.cluster.nodes id) ((before.stop peer).cluster.nodes id) := by
  apply progress_update
  exact ⟨UInt64.le_refl _, by simp [Node.afterCrash]⟩

private theorem Run.configure_progress {rules : Rules} {before after : Run} {peer command change result}
    (taken : before.configure rules peer command change result = some after) (id : Peer) :
    Progress (before.cluster.nodes id) (after.cluster.nodes id) := by
  cases plan : before.planConfiguration rules peer command change with
  | none => simp [Run.configure, plan] at taken
  | some next =>
    have term := (appendMembership_preserves_vote (Run.configurationPlan plan).1).1
    have written := Run.writeLocal_progress (before := before) (command := command) (next := next)
      (by simpa only [Run.replica_hard] using term) id
    cases result with
    | synced =>
      simp [Run.configure, plan] at taken
      exact taken ▸ written
    | failed survives =>
      cases survives <;> simp [Run.configure, plan] at taken <;> subst after
      · exact Run.stop_progress before peer id
      · exact written.trans (Run.stop_progress _ peer id)

private theorem step_progress {rules : Rules} {before after : Run} {event : Event}
    (taken : step rules before event = some after) (id : Peer) :
    Progress (before.cluster.nodes id) (after.cluster.nodes id) := by
  cases event <;> simp only [step] at taken
  case start => exact Run.start_progress taken id
  case request =>
    obtain ⟨cluster, delivered, rfl⟩ := Run.request_result taken
    refine ⟨deliverVote_term_monotone delivered id, ?_⟩
    intro _ campaign active
    have prior := (deliverVote_keeps_active_campaign delivered active).1
    have entries : (cluster.nodes id).entries = (before.cluster.nodes id).entries :=
      congrArg Prod.fst (deliverVote_keeps_disk_log delivered id)
    refine ⟨by simp [prior], ?_⟩
    change _ <+: (cluster.nodes id).entries
    rw [entries]
    exact List.prefix_refl _
  case reply =>
    obtain ⟨grant, _, _, _, role, rfl⟩ := Run.reply_transition taken
    apply progress_update
    refine ⟨?_, fun _ _ _ => ⟨?_, List.prefix_refl _⟩⟩
    · simpa only [Run.replica_hard] using receiveVoteReply_term_monotone (before.replica rules grant.candidate)
        ⟨grant.voter, grant.term, grant.term, true⟩
    · have ballot := congrArg Role.ballot role
      rw [Run.replica_ballot] at ballot
      cases live : (before.cluster.nodes grant.candidate).campaign <;> simp [Role.ballot, live] at ballot ⊢
  case propose peer command =>
    cases admitted : before.admitProposal rules peer command <;>
      cases assigned : appendLocal (before.replica rules peer) maxTerm <;>
      simp [Run.propose, admitted, assigned] at taken
    subst after
    have term := (appendLocal_extends _ _ _ assigned).2.2.1
    exact Run.writeLocal_progress (by simpa only [Run.replica_hard] using term) id
  case configure | failConfigure => exact Run.configure_progress taken id
  case send peer recipient prev count =>
    cases role : (before.replica rules peer).role <;>
      cases made : (before.cluster.nodes peer).makeAppend peer recipient prev count <;>
      simp [Run.send, role, made] at taken
    obtain ⟨_, rfl⟩ := taken
    exact progress_same _
  case append | restart =>
    obtain ⟨_, delivered, rfl⟩ := Option.map_eq_some_iff.mp taken
    exact progress_step (step_facts delivered) id
  case failAppend =>
    obtain ⟨_, delivered, rfl⟩ := Option.map_eq_some_iff.mp taken
    obtain ⟨_, _, _, _, stopped, rfl⟩ := failAppend_result delivered
    exact progress_update (progress_failed_append stopped) id
  case count slot =>
    cases selected : before.cluster.network[slot]? with
    | none => simp [Run.count, selected] at taken
    | some message =>
      cases message with
      | acknowledged append =>
        cases role : (before.replica rules append.sender).role <;> simp [Run.count, selected, role] at taken
        obtain ⟨_, rfl⟩ := taken
        apply progress_update
        exact ⟨UInt64.le_refl _, fun _ _ active => ⟨by simp [Node.recordMatch] at active; simp [active], List.prefix_refl _⟩⟩
      | _ => simp [Run.count, selected] at taken
  case commit peer =>
    unfold Run.commit at taken
    dsimp only at taken
    split at taken
    · split at taken
      · contradiction
      · cases Option.some.inj taken
        split <;> split <;> by_cases same : id = peer <;>
          try simp only [Cluster.recordCommit, Cluster.update, same, ite_true, ite_false]
        all_goals
          try subst id
          refine ⟨UInt64.le_refl _, ?_⟩
          intro _ campaign active
          first
          | change none = some campaign at active; contradiction
          | exact ⟨Option.isSome_iff_exists.mpr ⟨_, active⟩, List.prefix_refl _⟩
    · contradiction
  case drop => exact (Option.some.inj taken) ▸ progress_same _
  case crash peer => exact (Option.some.inj taken) ▸ Run.stop_progress before peer id

private theorem step_nonballot_keeps_campaign {rules : Rules} {before after : Run} {event : Event}
    (taken : step rules before event = some after) (peer : Peer) {campaign : Campaign}
    (active : (after.cluster.nodes peer).campaign = some campaign)
    (notStart : ∀ id write, event ≠ .start id write) (notReply : ∀ slot, event ≠ .reply slot) :
    (before.cluster.nodes peer).campaign = some campaign ∧ after.startingVoters peer = before.startingVoters peer := by
  cases event <;> simp only [step] at taken
  case start => exact (notStart _ _ rfl).elim
  case reply => exact (notReply _ rfl).elim
  case request =>
    obtain ⟨_, delivered, rfl⟩ := Run.request_result taken
    exact ⟨(deliverVote_keeps_active_campaign delivered active).1, rfl⟩
  case propose writer command =>
    cases admitted : before.admitProposal rules writer command <;>
      cases assigned : appendLocal (before.replica rules writer) maxTerm <;>
      simp [Run.propose, admitted, assigned] at taken
    subst after
    exact ⟨by by_cases same : peer = writer <;>
      simpa [Run.writeLocal, Cluster.recordProposal, Cluster.update, same] using active, rfl⟩
  case configure writer command change =>
    cases plan : before.planConfiguration rules writer command change with
    | none => simp [Run.configure, plan] at taken
    | some next =>
      simp [Run.configure, plan] at taken
      subst after
      exact ⟨by by_cases same : peer = writer <;>
        simpa [Run.writeLocal, Cluster.recordProposal, Cluster.update, same] using active, rfl⟩
  case failConfigure writer command change survives =>
    cases plan : before.planConfiguration rules writer command change with
    | none => simp [Run.configure, plan] at taken
    | some next =>
      cases survives <;> simp [Run.configure, plan] at taken <;> subst after <;>
        refine ⟨?_, rfl⟩ <;> by_cases same : peer = writer <;>
        simp [Run.stop, Run.writeLocal, Cluster.recordProposal, Cluster.update, Node.afterCrash, same] at active ⊢ <;> exact active
  case send sender recipient prev count =>
    cases role : (before.replica rules sender).role <;>
      cases made : (before.cluster.nodes sender).makeAppend sender recipient prev count <;>
      simp [Run.send, role, made] at taken
    obtain ⟨_, rfl⟩ := taken
    exact ⟨active, rfl⟩
  case append slot =>
    obtain ⟨_, delivered, rfl⟩ := Option.map_eq_some_iff.mp taken
    cases packet : before.cluster.network[slot]? with
    | none => simp [ClusterHistory.step, packet] at delivered
    | some message =>
      cases message with
      | append append =>
        cases online : (before.cluster.nodes append.recipient).online <;>
          simp [ClusterHistory.step, packet, online] at delivered
        obtain rfl := delivered
        refine ⟨?_, rfl⟩
        by_cases same : peer = append.recipient
        · subst peer
          by_cases stale : append.term < (before.cluster.nodes append.recipient).hard.term <;>
            simp [Cluster.handleAppend, Cluster.update, Node.receiveAppend, stale] at active
          exact active
        · simpa [Cluster.handleAppend, Cluster.update, same] using active
      | _ => simp [ClusterHistory.step, packet] at delivered
  case failAppend =>
    obtain ⟨_, delivered, rfl⟩ := Option.map_eq_some_iff.mp taken
    obtain ⟨append, _, _, _, failed, rfl⟩ := failAppend_result delivered
    refine ⟨?_, rfl⟩
    by_cases same : peer = append.recipient <;> simp [Cluster.update, same, failed_append_ends_campaign failed] at active
    exact active
  case count slot =>
    cases packet : before.cluster.network[slot]? with
    | none => simp [Run.count, packet] at taken
    | some message =>
      cases message with
      | acknowledged reply =>
        cases role : (before.replica rules reply.sender).role <;> simp [Run.count, packet, role] at taken
        obtain ⟨_, rfl⟩ := taken
        exact ⟨by by_cases same : peer = reply.sender <;> simpa [Cluster.update, Node.recordMatch, same] using active, rfl⟩
      | _ => simp [Run.count, packet] at taken
  case commit writer =>
    cases role : (before.replica rules writer).role <;> simp [Run.commit, role] at taken
    obtain ⟨_, rfl⟩ := taken
    generalize commitAsLeader (before.replica rules writer) ((before.cluster.nodes writer).commitMatches writer)
      (before.cluster.nodes writer).committed (before.cluster.nodes writer).indexedTerms = index at active ⊢
    cases committedRole : (membershipCommitted (before.replica rules writer) index).role <;>
      by_cases advanced : (before.cluster.nodes writer).committed < index <;> by_cases same : peer = writer <;>
      simp [committedRole, advanced, Cluster.recordCommit, Cluster.update, same] at active ⊢ <;> exact active
  case drop =>
    cases Option.some.inj taken
    exact ⟨active, rfl⟩
  case crash writer =>
    cases Option.some.inj taken
    exact ⟨by by_cases same : peer = writer <;> simp [Cluster.update, Node.afterCrash, same] at active <;> exact active, rfl⟩
  case restart writer =>
    obtain ⟨_, reopened, rfl⟩ := Option.map_eq_some_iff.mp taken
    simp only [ClusterHistory.step] at reopened
    split at reopened
    · contradiction
    · cases Option.some.inj reopened
      exact ⟨by by_cases same : peer = writer <;> simpa [Cluster.update, same] using active, rfl⟩

private theorem Run.started_records_wins {rules : Rules} {before after : Run} {starter write}
    (known : SavedWins before) (started : before.start rules starter write = some after) : SavedWins after := by
  cases online : (before.cluster.nodes starter).online with
  | false => simp [Run.start, online] at started
  | true =>
    cases saved : writeCampaign (before.replica rules starter) rules.base (rules.slots (before.cluster.nodes starter))
        starter maxTerm write with
    | none => simp [Run.start, online, saved] at started
    | some result =>
      cases live : result.live with
      | none =>
        simp [Run.start, online, saved, live] at started
        subst after
        intro peer campaign active won
        by_cases same : peer = starter
        · simp [Cluster.update, Node.afterCrash, same] at active
        · have previous : (before.cluster.nodes peer).campaign = some campaign :=
            by simpa [Cluster.update, same] using active
          simpa [WinningLog, Cluster.update, same] using known peer campaign previous won
      | some next =>
        simp [Run.start, online, saved, live] at started
        subst after
        exact Run.saveBallot_records_wins known starter _ next
          (fun _ _ role => writeCampaign_candidate_waits saved live role)

/-- An elected ballot names the win that installed it. The log at the
win is still a prefix of the live leader's disk. -/
theorem Reached.live_winner {rules : Rules} {run : Run} (reached : Reached rules run)
    (peer : Peer) {campaign : Campaign} (active : (run.cluster.nodes peer).campaign = some campaign)
    (won : elected (run.startingVoters peer) campaign = true) :
    ∃ win ∈ run.wins, win.configuration = run.startingVoters peer ∧ win.campaign = campaign ∧
      win.entries <+: (run.cluster.nodes peer).entries := by
  have saved : SavedWins run := by
    clear active won campaign peer
    induction reached with
    | initial => intro _ _ active; simp at active
    | @next before after prior event taken known =>
      by_cases start : ∃ id write, event = .start id write
      · obtain ⟨id, write, rfl⟩ := start
        exact Run.started_records_wins known taken
      by_cases reply : ∃ slot, event = .reply slot
      · obtain ⟨slot, rfl⟩ := reply
        obtain ⟨grant, _, _, _, role, rfl⟩ := Run.reply_transition taken
        exact Run.saveBallot_records_wins known grant.candidate _ _ (fun _ _ nextRole =>
          receiveVoteReply_candidate_waits role (Run.candidate_waiting role) nextRole)
      intro id c live electedHere
      obtain ⟨previous, voters⟩ := step_nonballot_keeps_campaign taken id live
        (fun p w h => start ⟨p, w, h⟩) (fun s h => reply ⟨s, h⟩)
      have oldTerm := prior.ballots_at_term id c previous
      have newTerm := step_keeps_ballots_at_term prior.ballots_at_term taken id c live
      have log := ((step_progress taken id).campaign (newTerm.symm.trans oldTerm) c live).2
      exact known.carry (step_keeps_wins taken) id c previous voters log electedHere
  exact saved peer campaign active won

/-- The durable term never goes backwards. A campaign still live in
that term keeps the old log as a prefix across the history segment. -/
theorem Continues.progress {rules : Rules} {before after : Run} (later : Continues rules before after)
    (id : Peer) : Progress (before.cluster.nodes id) (after.cluster.nodes id) := by
  induction later with
  | here => exact progress_same _
  | next _ _ taken known => exact known.trans (step_progress taken id)

/-- A new win goes at the head of the ledger. Later steps preserve the
order of all older wins. -/
theorem Continues.wins_suffix {rules : Rules} {before after : Run} (path : Continues rules before after) :
    before.wins <:+ after.wins := by
  induction path with
  | here => exact List.suffix_refl _
  | next _ _ taken known => exact known.trans (step_wins_suffix taken)

theorem Continues.wins_subset {rules : Rules} {before after : Run} (path : Continues rules before after) :
    before.wins ⊆ after.wins := path.wins_suffix.subset

theorem Continues.trans {rules : Rules} {before middle after : Run}
    (first : Continues rules before middle) (second : Continues rules middle after) : Continues rules before after := by
  induction second with
  | here => exact first
  | next _ event taken prior => exact .next prior event taken

private theorem ordered_of_same_records {before after : Node}
    (known : OrderedTerms before.hard.term before.entries) (same : after.diskLog = before.diskLog)
    (term : before.hard.term ≤ after.hard.term) : OrderedTerms after.hard.term after.entries := by
  have entries : after.entries = before.entries := congrArg Prod.fst same
  rw [entries]
  exact known.raise term

private theorem Run.writeLocal_keeps_terms {before : Run} {peer command next}
    (terms : Terms before.cluster) (same : next.hard.term = (before.cluster.nodes peer).hard.term) :
    Terms (before.writeLocal peer command next).cluster := by
  let node := before.cluster.nodes peer
  let written : Node := { node with hard := next.hard, entries := node.entries ++ [⟨node.hard.term, command⟩] }
  have ordered : OrderedTerms written.hard.term written.entries := by
    change OrderedTerms next.hard.term (node.entries ++ [⟨node.hard.term, command⟩])
    rw [same]
    exact (terms.disks peer).snoc command
  have updated := terms.update (peer := peer) ordered
  exact ⟨updated.disks, updated.queued⟩

private theorem Run.stop_keeps_terms {before : Run} (terms : Terms before.cluster) (peer : Peer) :
    Terms (before.stop peer).cluster := terms.update (terms.disks peer)

private theorem Run.configure_keeps_terms {rules : Rules} {before after : Run} {peer command change result}
    (terms : Terms before.cluster) (taken : before.configure rules peer command change result = some after) :
    Terms after.cluster := by
  cases plan : before.planConfiguration rules peer command change with
  | none => simp [Run.configure, plan] at taken
  | some next =>
    have term := (appendMembership_preserves_vote (Run.configurationPlan plan).1).1
    have written := Run.writeLocal_keeps_terms (peer := peer) (command := command) (next := next) terms
      (by simpa only [Run.replica_hard] using term)
    cases result with
    | synced =>
      simp [Run.configure, plan] at taken
      exact taken ▸ written
    | failed survives =>
      cases survives <;> simp [Run.configure, plan] at taken <;> subst after
      · exact Run.stop_keeps_terms terms peer
      · exact Run.stop_keeps_terms written peer

private theorem Run.commit_keeps_terms {rules : Rules} {before after : Run} {peer}
    (terms : Terms before.cluster) (taken : before.commit rules peer = some after) : Terms after.cluster := by
  unfold Run.commit at taken
  dsimp only at taken
  split at taken
  · split at taken
    · contradiction
    · cases Option.some.inj taken
      generalize commitAsLeader (before.replica rules peer) ((before.cluster.nodes peer).commitMatches peer)
        (before.cluster.nodes peer).committed (before.cluster.nodes peer).indexedTerms = index
      let committed := if (before.cluster.nodes peer).committed < index then before.cluster.recordCommit peer index else before.cluster
      have saved : Terms committed := by
        unfold committed
        split
        · have updated := terms.update (peer := peer) (node := { before.cluster.nodes peer with committed := index })
            (terms.disks peer)
          exact ⟨updated.disks, updated.queued⟩
        · exact terms
      change Terms (match (membershipCommitted (before.replica rules peer) index).role with
        | .follower => committed.update peer { committed.nodes peer with campaign := none, matchIndex := fun _ => 0 }
        | _ => committed)
      split
      · exact saved.update (node := { committed.nodes peer with campaign := none, matchIndex := fun _ => 0 }) (saved.disks peer)
      · exact saved
  · contradiction

private theorem step_keeps_terms {rules : Rules} {before after : Run} {event : Event}
    (terms : Terms before.cluster) (taken : step rules before event = some after) : Terms after.cluster := by
  cases event
  case start =>
    refine ⟨fun id => ordered_of_same_records (terms.disks id) (Run.start_keeps_disk_log taken id)
      (Run.start_progress taken id).term, ?_⟩
    intro append queued
    rcases Run.start_packet_source taken queued with old | ⟨_, _, impossible⟩
    · exact terms.queued append old
    · cases impossible
  case request =>
    obtain ⟨_, delivered, rfl⟩ := Run.request_result taken
    exact ⟨fun id => ordered_of_same_records (terms.disks id) (deliverVote_keeps_disk_log delivered id)
      (deliverVote_term_monotone delivered id),
      fun append queued => terms.queued append (deliverVote_packet_source delivered (by simp) queued)⟩
  case reply =>
    have disk := step_vote_keeps_disk_log trivial taken
    obtain ⟨_, _, rfl⟩ := Run.reply_result taken
    exact ⟨fun id => ordered_of_same_records (terms.disks id) (disk id) (step_progress taken id).term, terms.queued⟩
  case propose peer command =>
    cases admitted : before.admitProposal rules peer command <;>
      cases assigned : appendLocal (before.replica rules peer) maxTerm <;>
      simp [step, Run.propose, admitted, assigned] at taken
    subst after
    apply Run.writeLocal_keeps_terms terms
    simpa only [Run.replica_hard] using (appendLocal_extends _ _ _ assigned).2.2.1
  case configure | failConfigure =>
    simp only [step] at taken
    exact Run.configure_keeps_terms terms taken
  case send peer recipient prev count =>
    cases role : (before.replica rules peer).role <;>
      cases packet : (before.cluster.nodes peer).makeAppend peer recipient prev count <;>
      simp [step, Run.send, role, packet] at taken
    obtain ⟨_, rfl⟩ := taken
    exact terms.sent packet
  case count slot =>
    simp only [step] at taken
    cases packet : before.cluster.network[slot]? with
    | none => simp [Run.count, packet] at taken
    | some message =>
      cases message with
      | acknowledged append =>
        cases role : (before.replica rules append.sender).role <;> simp [Run.count, packet, role] at taken
        obtain ⟨_, rfl⟩ := taken
        exact terms.update (terms.disks append.sender)
      | _ => simp [Run.count, packet] at taken
  case commit => exact Run.commit_keeps_terms terms taken
  case append | restart =>
    obtain ⟨_, delivered, rfl⟩ := Option.map_eq_some_iff.mp taken
    exact terms.step (step_facts delivered)
  case drop slot => exact (Option.some.inj taken) ▸ terms.step (StepFacts.drop (voters := []) slot)
  case crash peer => exact (Option.some.inj taken) ▸ terms.step (StepFacts.crash (voters := []) peer)
  case failAppend =>
    obtain ⟨_, failed, rfl⟩ := Option.map_eq_some_iff.mp taken
    exact terms.failed_append failed

/-- Each durable log has terms in ascending order. Its newest record
cannot have a term greater than the replica's durable term. -/
theorem Reached.disk_terms {rules : Rules} {run : Run} (reached : Reached rules run) (peer : Peer) :
    OrderedTerms (run.cluster.nodes peer).hard.term (run.cluster.nodes peer).entries := by
  have terms : Terms run.cluster := by
    induction reached with
    | initial => exact ⟨fun _ => ⟨by simp, by simp⟩, by simp⟩
    | next _ _ taken ih => exact step_keeps_terms ih taken
  exact terms.disks peer

/-- A candidate carries only earlier records into its campaign. The
same holds for a delayed vote request traced to that campaign's start. -/
theorem Reached.request_uses_earlier_records {rules : Rules} {run : Run} (reached : Reached rules run)
    {voter : Peer} {request : VoteRequest} (queued : Message.request voter request ∈ run.cluster.network) :
    ∃ before launched, Reached rules before ∧ Continues rules launched run ∧
      step rules before (.start request.candidate .written) = some launched ∧
      Message.request voter request ∉ before.cluster.network ∧ Message.request voter request ∈ launched.cluster.network ∧
      ∀ entry ∈ (before.cluster.nodes request.candidate).entries, entry.term < request.term := by
  obtain ⟨before, launched, prior, later, started, new, sent⟩ := reached.request_trace queued
  obtain ⟨_, _, _, _, term, _⟩ := Run.started_request_source started sent new
  have raised := (Run.synced_start_raises_term started).1
  exact ⟨before, launched, prior, later, started, new, sent, fun entry member =>
    UInt64.lt_of_le_of_lt ((prior.disk_terms request.candidate).past entry member) (term ▸ raised)⟩

private theorem Run.sent_append_source {rules : Rules} {before after : Run} {peer recipient prev count}
    (sent : before.send rules peer recipient prev count = some after) :
    ∃ append voters campaign, ∃ won : elected voters campaign = true,
      (before.replica rules peer).role = .leader voters campaign won ∧
      (before.cluster.nodes peer).makeAppend peer recipient prev count = some append ∧
      after.cluster.network = .append append :: before.cluster.network := by
  cases role : (before.replica rules peer).role with
  | follower => simp [Run.send, role] at sent
  | candidate _ _ => simp [Run.send, role] at sent
  | leader voters campaign won =>
    cases packet : (before.cluster.nodes peer).makeAppend peer recipient prev count with
    | none => simp [Run.send, role, packet] at sent
    | some append =>
      simp [Run.send, role, packet] at sent
      obtain ⟨_, rfl⟩ := sent
      exact ⟨append, voters, campaign, won, rfl, rfl, rfl⟩

private theorem Run.leader_ballot_on_disk {rules : Rules} {run : Run} {peer voters campaign won}
    (leading : (run.replica rules peer).role = .leader voters campaign won) :
    (run.cluster.nodes peer).campaign = some campaign ∧ run.startingVoters peer = voters := by
  have ballot : (run.replica rules peer).role.ballot = some (voters, campaign) := by simp [leading, Role.ballot]
  rw [Run.replica_ballot] at ballot
  obtain ⟨saved, active, same⟩ := Option.map_eq_some_iff.mp ballot
  obtain ⟨configuration, rfl⟩ := Prod.mk.inj same
  exact ⟨active, configuration⟩

/-- A new append uses the leader's ballot, durable term and log at
send time. The campaign counts only votes found in the durable ledger. -/
theorem Reached.sent_append_has_leader {rules : Rules} {before after : Run} (reached : Reached rules before)
    {peer recipient prev count} (sent : step rules before (.send peer recipient prev count) = some after) :
    ∃ append voters campaign, after.cluster.network = .append append :: before.cluster.network ∧
      (before.cluster.nodes peer).makeAppend peer recipient prev count = some append ∧
      append.sender = campaign.candidate ∧ append.term = campaign.term ∧ elected voters campaign = true ∧
      GrantHistory.Supported before.cluster.grants campaign := by
  obtain ⟨append, voters, campaign, won, leading, made, queued⟩ := Run.sent_append_source sent
  obtain ⟨active, _⟩ := Run.leader_ballot_on_disk leading
  obtain ⟨candidate, supports⟩ := reached.grant_ledger.campaigns peer campaign active
  have term := reached.ballots_at_term peer campaign active
  obtain ⟨sender, _, sentTerm, _, _⟩ := Node.makeAppend_source made
  exact ⟨append, voters, campaign, queued, made, sender.trans candidate.symm, sentTerm.trans term.symm, won, supports⟩

/-- Delivery, loss and restart cannot invent an append. A queued
append traces back to its sender's winning ballot and log at send time. -/
theorem Reached.queued_append_has_leader {rules : Rules} {run : Run} (reached : Reached rules run)
    {append : Append} (queued : Message.append append ∈ run.cluster.network) :
    ∃ before sent voters campaign, Reached rules before ∧ Continues rules sent run ∧
      (∃ prev count, step rules before (.send append.sender append.recipient prev count) = some sent ∧
        (before.cluster.nodes append.sender).makeAppend append.sender append.recipient prev count = some append) ∧
      append.sender = campaign.candidate ∧ append.term = campaign.term ∧ elected voters campaign = true ∧
      GrantHistory.Supported run.cluster.grants campaign := by
  induction reached with
  | initial => simp at queued
  | next prior event taken ih =>
    cases packet_source taken queued with
    | queued old =>
      obtain ⟨before, sent, voters, campaign, reached, later, source, sender, term, won, grants⟩ := ih old
      exact ⟨before, sent, voters, campaign, reached, .next later event taken, source, sender, term, won,
        fun voter vote => step_grants_subset taken (grants voter vote)⟩
    | @append peer recipient prev count _ added =>
      obtain ⟨_, voters, campaign, queued, made, sender, term, won, grants⟩ := prior.sent_append_has_leader taken
      have equal := Message.append.inj (List.cons.inj (queued.symm.trans added)).1
      cases equal
      obtain ⟨id, target, _, _⟩ := Node.makeAppend_source made
      exact ⟨_, _, voters, campaign, prior, .here, ⟨prev, count, by simpa only [id, target] using taken,
        by simpa only [id, target] using made⟩, sender, term, won,
        fun voter vote => step_grants_subset taken (grants voter vote)⟩

/-- Follow a queued append to the recorded win and the disk at send
time. The send has the winning log as a prefix. -/
theorem Reached.queued_append_follows_win {rules : Rules} {run : Run} (reached : Reached rules run)
    {append : Append} (queued : Message.append append ∈ run.cluster.network) :
    ∃ before win, Reached rules before ∧ Continues rules before run ∧ win ∈ before.wins ∧
      win.campaign.term = append.term ∧ win.campaign.candidate = append.sender ∧
      win.entries <+: (before.cluster.nodes append.sender).entries ∧
      ∃ prev count, (before.cluster.nodes append.sender).makeAppend append.sender append.recipient prev count = some append := by
  obtain ⟨before, _, _, _, atSend, later, ⟨prev, count, sent, made⟩, _, _, _, _⟩ := reached.queued_append_has_leader queued
  obtain ⟨_, _, campaign, won, leading, _, _⟩ := Run.sent_append_source sent
  obtain ⟨active, voters⟩ := Run.leader_ballot_on_disk leading
  obtain ⟨win, recorded, _, rfl, grows⟩ := atSend.live_winner append.sender active (voters.symm ▸ won)
  have term := atSend.ballots_at_term append.sender win.campaign active
  have sender := (atSend.grant_ledger.campaigns append.sender win.campaign active).1
  exact ⟨before, win, atSend, (Continues.next .here _ sent).trans later, recorded,
    term.trans (Node.makeAppend_source made).2.2.1.symm, sender, grows, prev, count, made⟩

/-- A queued append still fits its sender's log if the campaign is live
in the send term. Later commands or configuration entries can extend
that log without changing what the request sent. -/
theorem Reached.queued_append_in_live_log {rules : Rules} {run : Run} (reached : Reached rules run)
    {append : Append} (queued : Message.append append ∈ run.cluster.network)
    (term : (run.cluster.nodes append.sender).hard.term = append.term)
    (active : (run.cluster.nodes append.sender).campaign.isSome = true) :
    ∃ before, Reached rules before ∧ Continues rules before run ∧
      (before.cluster.nodes append.sender).entries <+: (run.cluster.nodes append.sender).entries ∧
      append.through ≤ (before.cluster.nodes append.sender).entries.length ∧
      ∃ count, append.request.entries = ((before.cluster.nodes append.sender).entries.drop append.request.prevIndex).take count := by
  obtain ⟨before, _, _, _, reached, later, ⟨_, count, sent, made⟩, _, _, _, _⟩ :=
    reached.queued_append_has_leader queued
  have sinceSend := (Continues.next .here _ sent).trans later
  obtain ⟨campaign, live⟩ := Option.isSome_iff_exists.mp active
  obtain ⟨_, _, sentTerm, _, batch⟩ := Node.makeAppend_source made
  have grown := ((sinceSend.progress append.sender).campaign (term.trans sentTerm) campaign live).2
  exact ⟨before, reached, sinceSend, grown, append_through_le_length made, count, batch⟩

/-- A positive reply comes from an accepted append on this history.
The write and its term describe the follower at acceptance, even if the
reply stays in flight after a crash or a log change. -/
theorem Reached.queued_acknowledgment_follows_write {rules : Rules} {run : Run}
    (reached : Reached rules run) {append : Append} (queued : Message.acknowledged append ∈ run.cluster.network) :
    ∃ before written slot edit, Reached rules before ∧ Reached rules written ∧ Continues rules written run ∧
      step rules before (.append slot) = some written ∧
      before.cluster.network[slot]? = some (.append append) ∧
      ((before.cluster.nodes append.recipient).planReceive append).2 = some edit ∧
      (written.cluster.nodes append.recipient).hard.term = append.term ∧
      append.through ≤ (written.cluster.nodes append.recipient).entries.length ∧
      (append.request.entries.map Entry.term <+:
        ((written.cluster.nodes append.recipient).entries.drop append.request.prevIndex).map Entry.term) ∧
      termAt Entry.term (written.cluster.nodes append.recipient).log append.through =
        some (append.request.endTerm Entry.term) := by
  induction reached with
  | initial => simp at queued
  | next prior event taken ih =>
    cases packet_source taken queued with
    | queued old =>
      obtain ⟨before, written, slot, edit, source, saved, later, delivered, selected, accepted, matched⟩ := ih old
      exact ⟨before, written, slot, edit, source, saved, .next later event taken, delivered, selected, accepted, matched⟩
    | @acknowledged slot _ edit selected accepted updated =>
      refine ⟨_, _, slot, edit, prior, .next prior _ taken, .here, taken, selected, accepted, ?_⟩
      rw [updated]
      have ⟨fits, batch⟩ := Node.receiveAppend_covers_terms accepted
      simpa [Cluster.handleAppend, Cluster.update] using
        And.intro (Node.receiveAppend_accepted_term accepted)
          (And.intro fits (And.intro batch (Node.receiveAppend_end_term accepted)))

private theorem Run.count_source {rules : Rules} {run after : Run} {slot : Nat}
    (counted : run.count rules slot = some after) :
    ∃ append, run.cluster.network[slot]? = some (.acknowledged append) ∧
      (run.cluster.nodes append.sender).hard.term = append.term ∧
      (run.cluster.nodes append.sender).campaign.isSome = true ∧
      (after.cluster.nodes append.sender).matchIndex append.recipient =
        max ((run.cluster.nodes append.sender).matchIndex append.recipient) append.through ∧
      after = { run with
        cluster := run.cluster.update append.sender ((run.cluster.nodes append.sender).recordMatch append.recipient append.through) } := by
  cases selected : run.cluster.network[slot]? with
  | none => simp [Run.count, selected] at counted
  | some message =>
    cases message with
    | acknowledged append =>
      cases role : (run.replica rules append.sender).role <;> simp [Run.count, selected, role] at counted
      obtain ⟨⟨_, term⟩, rfl⟩ := counted
      have live := congrArg (fun role : Role => role.ballot.isSome) role
      rw [Run.replica_ballot] at live
      refine ⟨append, rfl, term, ?_, by simp [Cluster.update, Node.recordMatch], rfl⟩
      simpa [Role.ballot] using live
    | _ => simp [Run.count, selected] at counted

private def SameScore (before after : Node) (voter : Peer) : Prop :=
  after.matchIndex voter = before.matchIndex voter ∧ after.hard.term = before.hard.term

private theorem Run.configure_keeps_score {rules : Rules} {before after : Run} {writer command change result}
    (taken : before.configure rules writer command change result = some after) {leader voter campaign}
    (active : (after.cluster.nodes leader).campaign = some campaign) :
    SameScore (before.cluster.nodes leader) (after.cluster.nodes leader) voter := by
  cases plan : before.planConfiguration rules writer command change with
  | none => simp [Run.configure, plan] at taken
  | some next =>
    have term := (appendMembership_preserves_vote (Run.configurationPlan plan).1).1
    rw [Run.replica_hard] at term
    cases result with
    | synced =>
      simp [Run.configure, plan] at taken
      subst after
      by_cases same : leader = writer <;> simp [SameScore, Run.writeLocal, Cluster.recordProposal, Cluster.update, same, term]
    | failed survives =>
      cases survives <;> simp [Run.configure, plan] at taken <;> subst after <;>
        by_cases same : leader = writer <;>
        simp [SameScore, Run.stop, Run.writeLocal, Cluster.recordProposal, Cluster.update, Node.afterCrash, same] at active ⊢

-- A positive score in a live ballot comes from an unchanged score in
-- the same term or a reply counted for this voter.
private theorem step_match_score {rules : Rules} {before after : Run} {event : Event}
    (taken : step rules before event = some after) (leader voter : Peer) {campaign : Campaign}
    (active : (after.cluster.nodes leader).campaign = some campaign)
    (positive : 0 < (after.cluster.nodes leader).matchIndex voter) :
    SameScore (before.cluster.nodes leader) (after.cluster.nodes leader) voter ∨
      ∃ slot append, event = .count slot ∧ before.cluster.network[slot]? = some (.acknowledged append) ∧
        append.sender = leader ∧ append.recipient = voter ∧
        append.term = (before.cluster.nodes leader).hard.term ∧
        (after.cluster.nodes leader).hard.term = (before.cluster.nodes leader).hard.term ∧
        append.through = (after.cluster.nodes leader).matchIndex voter := by
  cases event <;> simp only [step] at taken
  case count slot =>
    obtain ⟨append, queued, term, _, _, rfl⟩ := Run.count_source taken
    by_cases sender : leader = append.sender
    · subst leader
      by_cases recipient : voter = append.recipient
      · subst voter
        by_cases newer : append.through ≤ (before.cluster.nodes append.sender).matchIndex append.recipient
        · exact Or.inl (by simp [SameScore, Cluster.update, Node.recordMatch, Nat.max_eq_left newer])
        · exact Or.inr ⟨slot, append, rfl, queued, rfl, rfl, term.symm,
            by simp [Cluster.update, Node.recordMatch],
            by simp [Cluster.update, Node.recordMatch, Nat.max_eq_right (Nat.le_of_not_ge newer)]⟩
      · exact Or.inl (by simp [SameScore, Cluster.update, Node.recordMatch, recipient])
    · exact Or.inl (by simp [SameScore, Cluster.update, sender])
  all_goals left
  case start peer write =>
    cases online : (before.cluster.nodes peer).online with
    | false => simp [Run.start, online] at taken
    | true =>
      cases saved : writeCampaign (before.replica rules peer) rules.base (rules.slots (before.cluster.nodes peer))
          peer maxTerm write with
      | none => simp [Run.start, online, saved] at taken
      | some result =>
        cases live : result.live <;> simp [Run.start, online, saved, live] at taken <;> subst after <;>
          by_cases same : leader = peer <;>
          simp [SameScore, Run.saveBallot, Cluster.update, Node.afterCrash, same] at positive ⊢
  case request =>
    obtain ⟨_, delivered, rfl⟩ := Run.request_result taken
    obtain ⟨_, term, scores⟩ := deliverVote_keeps_active_campaign delivered active
    exact ⟨congrFun scores voter, term⟩
  case reply =>
    obtain ⟨grant, _, rfl⟩ := Run.reply_result taken
    by_cases same : leader = grant.candidate
    · subst leader
      simp only [Run.saveBallot, Cluster.update, ite_true, Option.map_eq_some_iff] at active
      obtain ⟨⟨voters, ballot⟩, live, _⟩ := active
      have hard := receiveVoteReply_hard_with_ballot live
      simp [SameScore, Run.saveBallot, Cluster.update, hard, Run.replica_hard]
    · simp [SameScore, Run.saveBallot, Cluster.update, same]
  case propose peer command =>
    cases admitted : before.admitProposal rules peer command <;>
      cases assigned : appendLocal (before.replica rules peer) maxTerm <;>
      simp [Run.propose, admitted, assigned] at taken
    subst after
    have term := (appendLocal_extends _ _ _ assigned).2.2.1
    rw [Run.replica_hard] at term
    by_cases same : leader = peer <;> simp [SameScore, Run.writeLocal, Cluster.recordProposal, Cluster.update, same, term]
  case configure | failConfigure => exact Run.configure_keeps_score taken active
  case send =>
    obtain ⟨_, _, _, _, role, made, _⟩ := Run.sent_append_source taken
    simp [Run.send, role, made] at taken
    obtain ⟨_, rfl⟩ := taken
    exact ⟨rfl, rfl⟩
  case append slot =>
    obtain ⟨cluster, delivered, rfl⟩ := Option.map_eq_some_iff.mp taken
    cases packet : before.cluster.network[slot]? with
    | none => simp [ClusterHistory.step, packet] at delivered
    | some message =>
      cases message with
      | append append =>
        cases online : (before.cluster.nodes append.recipient).online <;>
          simp [ClusterHistory.step, packet, online] at delivered
        subst cluster
        by_cases same : leader = append.recipient
        · subst leader
          simp only [Cluster.handleAppend, Cluster.update, ite_true] at active
          have old := (before.cluster.nodes append.recipient).receiveAppend_campaign_keeps_log append campaign active
          refine ⟨?_, by simpa [Cluster.handleAppend, Cluster.update] using congrArg State.term old.1⟩
          simp [Cluster.handleAppend, Cluster.update, Node.receiveAppend] at active ⊢
          simp [active]
        · simp [SameScore, Cluster.handleAppend, Cluster.update, same]
      | _ => simp [ClusterHistory.step, packet] at delivered
  case failAppend =>
    obtain ⟨_, delivered, rfl⟩ := Option.map_eq_some_iff.mp taken
    obtain ⟨append, _, _, _, failed, rfl⟩ := failAppend_result delivered
    by_cases same : leader = append.recipient <;>
      simp [SameScore, Cluster.update, same, failed_append_ends_campaign failed] at active ⊢
  case commit peer =>
    cases role : (before.replica rules peer).role <;> simp [Run.commit, role] at taken
    obtain ⟨_, rfl⟩ := taken
    generalize commitAsLeader (before.replica rules peer) ((before.cluster.nodes peer).commitMatches peer)
      (before.cluster.nodes peer).committed (before.cluster.nodes peer).indexedTerms = index at active ⊢
    cases committedRole : (membershipCommitted (before.replica rules peer) index).role <;>
      by_cases advanced : (before.cluster.nodes peer).committed < index <;> by_cases same : leader = peer <;>
      simp [SameScore, committedRole, advanced, Cluster.recordCommit, Cluster.update, same] at active ⊢
  case drop => exact (Option.some.inj taken) ▸ ⟨rfl, rfl⟩
  case crash peer =>
    cases Option.some.inj taken
    by_cases same : leader = peer <;> simp [SameScore, Cluster.update, Node.afterCrash, same] at active ⊢
  case restart peer =>
    obtain ⟨_, reopened, rfl⟩ := Option.map_eq_some_iff.mp taken
    simp only [ClusterHistory.step] at reopened
    split at reopened
    · contradiction
    · cases Option.some.inj reopened
      by_cases same : leader = peer <;> simp [SameScore, Cluster.update, same]

/-- Counting a reply uses its own last index and a write from the
leader's term. It does not use the follower's current tip. -/
theorem Reached.counted_append_follows_write {rules : Rules} {run after : Run} (reached : Reached rules run)
    {slot : Nat} (counted : step rules run (.count slot) = some after) :
    ∃ append written, run.cluster.network[slot]? = some (.acknowledged append) ∧
      Reached rules written ∧ Continues rules written run ∧
      (written.cluster.nodes append.recipient).hard.term = (run.cluster.nodes append.sender).hard.term ∧
      append.through ≤ (written.cluster.nodes append.recipient).entries.length ∧
      (after.cluster.nodes append.sender).matchIndex append.recipient =
        max ((run.cluster.nodes append.sender).matchIndex append.recipient) append.through := by
  obtain ⟨append, selected, term, _, score, _⟩ := Run.count_source counted
  obtain ⟨_, written, _, _, _, saved, later, _, _, _, acceptedTerm, fits, _⟩ :=
    reached.queued_acknowledgment_follows_write (List.mem_of_getElem? selected)
  exact ⟨append, written, selected, saved, later, acceptedTerm.trans term.symm, fits, score⟩

/-- A counted reply covers the terms of its batch on both disks. Even
a heartbeat matches the term at the index it acknowledges. The follower
may have changed its log since it accepted the request. -/
theorem Reached.counted_append_covers_both_logs {rules : Rules} {run after : Run} (reached : Reached rules run)
    {slot : Nat} (counted : step rules run (.count slot) = some after) :
    ∃ append written, run.cluster.network[slot]? = some (.acknowledged append) ∧
      Reached rules written ∧ Continues rules written run ∧
      append.request.entries <+: (run.cluster.nodes append.sender).entries.drop append.request.prevIndex ∧
      append.request.entries.map Entry.term <+:
        ((written.cluster.nodes append.recipient).entries.drop append.request.prevIndex).map Entry.term ∧
      append.through ≤ (run.cluster.nodes append.sender).entries.length ∧
      append.through ≤ (written.cluster.nodes append.recipient).entries.length ∧
      (after.cluster.nodes append.sender).matchIndex append.recipient =
        max ((run.cluster.nodes append.sender).matchIndex append.recipient) append.through ∧
      termAt Entry.term (run.cluster.nodes append.sender).log append.through = some (append.request.endTerm Entry.term) ∧
      termAt Entry.term (written.cluster.nodes append.recipient).log append.through =
        some (append.request.endTerm Entry.term) ∧
      (written.cluster.nodes append.recipient).hard.term = append.term := by
  obtain ⟨append, selected, term, live, score, _⟩ := Run.count_source counted
  obtain ⟨receiving, written, arrival, _, receivingReached, saved, later, received, packet, _, acceptedTerm,
    diskFits, diskTerms, diskEnd⟩ :=
    reached.queued_acknowledgment_follows_write (List.mem_of_getElem? selected)
  obtain ⟨source, _, _, _, _, toReceiver, ⟨_, count, sent, made⟩, _, _, _, _⟩ :=
    receivingReached.queued_append_has_leader (List.mem_of_getElem? packet)
  have fromSource := (Continues.next .here _ sent).trans toReceiver
  have toWrite := Continues.next fromSource (.append arrival) received
  have toCount := toWrite.trans later
  obtain ⟨campaign, active⟩ := Option.isSome_iff_exists.mp live
  obtain ⟨_, _, sendTerm, _, batch⟩ := Node.makeAppend_source made
  have grew := ((toCount.progress append.sender).campaign (term.trans sendTerm) campaign active).2
  have sendFits := append_through_le_length made
  refine ⟨append, written, selected, saved, later, ?_, diskTerms, Nat.le_trans sendFits grew.length_le,
    diskFits, score, ?_, diskEnd, acceptedTerm⟩
  · obtain ⟨suffix, extended⟩ := grew
    have previous : append.request.prevIndex ≤ (source.cluster.nodes append.sender).entries.length :=
      Nat.le_trans (by simp [Append.through]) sendFits
    rw [← extended, List.drop_append_of_le_length previous, batch]
    exact (List.take_prefix count _).trans (List.prefix_append _ _)
  · have sentEnd := Node.makeAppend_end_term made
    exact termAt_of_prefix Entry.term (log := (source.cluster.nodes append.sender).log) sentEnd grew

/-- A positive match score in a live ballot names a reply counted in
its term. The term at that index still agrees with the follower's log
at acceptance, even after queue loss or a later follower write. -/
theorem Reached.match_score_follows_reply {rules : Rules} {run : Run} (reached : Reached rules run)
    (leader voter : Peer) {campaign : Campaign}
    (active : (run.cluster.nodes leader).campaign = some campaign)
    (positive : 0 < (run.cluster.nodes leader).matchIndex voter) :
    ∃ counting counted written slot append,
      step rules counting (.count slot) = some counted ∧
      counting.cluster.network[slot]? = some (.acknowledged append) ∧
      Reached rules written ∧ Continues rules written counting ∧ Continues rules counted run ∧
      append.sender = leader ∧ append.recipient = voter ∧
      append.term = (run.cluster.nodes leader).hard.term ∧
      append.through = (run.cluster.nodes leader).matchIndex voter ∧
      termAt Entry.term (run.cluster.nodes leader).log append.through = some (append.request.endTerm Entry.term) ∧
      termAt Entry.term (written.cluster.nodes voter).log append.through = some (append.request.endTerm Entry.term) ∧
      (written.cluster.nodes voter).hard.term = append.term := by
  induction reached generalizing campaign with
  | initial => contradiction
  | @next before after prior event taken known =>
    have segment := Continues.next .here event taken
    let oldLog := (before.cluster.nodes leader).log
    rcases step_match_score taken leader voter active positive with kept |
      ⟨slot, append, rfl, queued, sender, recipient, term, sameTerm, score⟩
    · obtain ⟨oldActive, grew⟩ := (segment.progress leader).campaign kept.2 campaign active
      obtain ⟨old, oldActive⟩ := Option.isSome_iff_exists.mp oldActive
      obtain ⟨counting, counted, written, slot, append, count, queued, saved, accepted, later, sender, recipient,
        term, score, last, follower, followerTerm⟩ := known oldActive (kept.1 ▸ positive)
      exact ⟨counting, counted, written, slot, append, count, queued, saved, accepted, later.trans segment,
        sender, recipient, term.trans kept.2.symm, score.trans kept.1.symm,
        termAt_of_prefix Entry.term (log := oldLog) last grew, follower, followerTerm⟩
    · obtain ⟨actual, written, selected, saved, accepted, _, _, _, _, _, senderEnd, followerEnd, followerTerm⟩ :=
        prior.counted_append_covers_both_logs taken
      cases Message.acknowledged.inj (Option.some.inj (selected.symm.trans queued))
      rw [sender] at senderEnd
      rw [recipient] at followerEnd followerTerm
      have grew := ((segment.progress leader).campaign sameTerm campaign active).2
      exact ⟨before, after, written, slot, append, taken, queued, saved, accepted, .here, sender, recipient,
        term.trans sameTerm.symm, score, termAt_of_prefix Entry.term (log := oldLog) senderEnd grew, followerEnd, followerTerm⟩

/-! ## Voters and scores at a commit advance -/

/-- A leader uses its saved election to act and the latest configuration
on its disk to count replicas for commit. These can be different voter sets. -/
structure CommitChoice (rules : Rules) (before : Run) (record : CommitRecord) : Prop where
  election : ∃ campaign, (before.cluster.nodes record.leader).campaign = some campaign ∧
    elected (before.startingVoters record.leader) campaign = true
  advanced : (before.cluster.nodes record.leader).committed < record.index
  term : (before.cluster.nodes record.leader).hard.term = record.term
  chosen : record.entries = (before.cluster.nodes record.leader).entries.take record.index
  currentEntry : ∃ entry, (before.cluster.nodes record.leader).entries[record.index - 1]? = some entry ∧
    entry.term = record.term
  quorum : replicated (rules.membership (before.cluster.nodes record.leader)).configuration
    ((before.cluster.nodes record.leader).commitMatches record.leader) record.index = true

-- State of the writer at the step that records this commit.
private def CommitAtWriter (run : Run) (record : CommitRecord) : Prop :=
  let node := run.cluster.nodes record.leader
  node.hard.term = record.term ∧ node.committed = record.index ∧ node.entries.take node.committed = record.entries

private theorem Run.commit_choice {rules : Rules} {before after : Run} {peer : Peer} {record : CommitRecord}
    (taken : before.commit rules peer = some after) (added : record ∈ after.cluster.commits)
    (new : record ∉ before.cluster.commits) :
    record.leader = peer ∧ CommitChoice rules before record ∧ CommitAtWriter after record := by
  cases role : (before.replica rules peer).role <;> simp [Run.commit, role] at taken
  rename_i voters campaign won
  obtain ⟨_, rfl⟩ := taken
  let node := before.cluster.nodes peer
  let state := before.replica rules peer
  let index := commitAsLeader state (node.commitMatches peer) node.committed node.indexedTerms
  let cluster := if node.committed < index then before.cluster.recordCommit peer index else before.cluster
  have member : record ∈ cluster.commits := by
    change record ∈ (match (membershipCommitted state index).role with
      | .follower => cluster.update peer { cluster.nodes peer with campaign := none, matchIndex := fun _ => 0 }
      | _ => cluster).commits at added
    split at added <;> exact added
  by_cases advanced : node.committed < index
  · simp only [cluster, advanced, ite_true, Cluster.recordCommit, List.mem_cons] at member
    rcases member with rfl | old
    · obtain ⟨membership, active, current, quorum⟩ := commitAsLeader_has_certificate _ _ _ _ advanced
      rw [Run.activeMembership_from_disk active] at quorum
      have ballot := congrArg Role.ballot role
      rw [Run.replica_ballot] at ballot
      have electedHere : node.campaign = some campaign ∧ voters = before.startingVoters peer := by
        cases atDisk : node.campaign <;> simp [node, atDisk, Role.ballot] at ballot
        exact ⟨by simp [ballot.2], ballot.1.symm⟩
      have current : (index, node.hard.term) ∈ node.indexedTerms := by
        simpa only [state, Run.replica_hard] using current
      obtain ⟨⟨entry, position⟩, onDisk, same⟩ := List.mem_map.mp current
      obtain ⟨indexEq, entryTerm⟩ := Prod.mk.inj same
      refine ⟨rfl, ⟨⟨campaign, electedHere.1, electedHere.2 ▸ won⟩, advanced, rfl, rfl,
        ⟨entry, indexEq ▸ (List.mk_mem_zipIdx_iff_le_and_getElem?_sub.mp onDisk).2, entryTerm⟩, quorum⟩, ?_⟩
      change CommitAtWriter { before with cluster := match (membershipCommitted state index).role with
        | .follower => cluster.update peer { cluster.nodes peer with campaign := none, matchIndex := fun _ => 0 }
        | _ => cluster } _
      cases (membershipCommitted state index).role <;>
        simp [CommitAtWriter, cluster, advanced, Cluster.recordCommit, Cluster.update, node]
    · exact (new old).elim
  · exact (new (by simpa [cluster, advanced] using member)).elim

/-- A local write extends the writer log in the term of its ballot.
This covers a configuration record that survives a failed sync. -/
private structure LocalWrite (rules : Rules) (before after : Run) (write : Proposal) : Prop where
  added : after.cluster.proposals = write :: before.cluster.proposals
  prior : write.prior = (before.cluster.nodes write.leader).entries
  term : write.entry.term = (before.cluster.nodes write.leader).hard.term
  leader : ∃ voters campaign won, (before.replica rules write.leader).role = .leader voters campaign won
  written : (after.cluster.nodes write.leader).entries = write.prior ++ [write.entry]
  durableTerm : (after.cluster.nodes write.leader).hard.term = write.entry.term
  planned : (rules.decode write.entry.command).configuration ≠ none →
    ∃ change next, before.planConfiguration rules write.leader write.entry.command change = some next
  other : ∀ peer, peer ≠ write.leader →
    (after.cluster.nodes peer).entries = (before.cluster.nodes peer).entries

private theorem LocalWrite.campaign {rules : Rules} {before after : Run} {write : Proposal}
    (recorded : LocalWrite rules before after write) :
    ∃ voters campaign, (before.cluster.nodes write.leader).campaign = some campaign ∧
      elected voters campaign = true := by
  obtain ⟨voters, campaign, won, role⟩ := recorded.leader
  have ballot : (before.replica rules write.leader).role.ballot = some (voters, campaign) := by
    simp [role, Role.ballot]
  have projected := congrArg (Option.map Prod.snd) ballot
  exact ⟨voters, campaign, by simpa [Run.replica_ballot, Option.map_map, Function.comp_def] using projected, won⟩

private theorem Run.wrote_local {rules : Rules} (before : Run) (peer : Peer) (command : Nat)
    (next : ReplicaState) (stops : Bool)
    (term : next.hard.term = (before.cluster.nodes peer).hard.term)
    (leader : ∃ voters campaign won, (before.replica rules peer).role = .leader voters campaign won)
    (planned : (rules.decode command).configuration ≠ none →
      ∃ change replica, before.planConfiguration rules peer command change = some replica) :
    ∃ write, LocalWrite rules before
      (if stops then (before.writeLocal peer command next).stop peer else before.writeLocal peer command next) write := by
  refine ⟨⟨peer, (before.cluster.nodes peer).entries, ⟨(before.cluster.nodes peer).hard.term, command⟩⟩, ?_⟩
  cases stops <;>
    exact ⟨rfl, rfl, rfl, leader,
      by simp [Run.writeLocal, Cluster.recordProposal, Run.stop, Cluster.update, Node.afterCrash],
      by simpa [Run.writeLocal, Cluster.recordProposal, Run.stop, Cluster.update, Node.afterCrash] using term,
      planned, fun id other => by simp [Run.writeLocal, Cluster.recordProposal, Run.stop, Cluster.update, other]⟩

private inductive AppendChange (node : Node) (append : Append) : Node → Prop where
  | received : AppendChange node append (node.receiveAppend append)
  | interrupted {stopped : Node} {disk : AppendDisk} :
      node.afterFailedAppend append disk = some stopped → AppendChange node append stopped

private theorem AppendChange.entries_from {before after : Node} {append : Append}
    (change : AppendChange before append after) :
    after.entries <+: before.entries ∨ after.entries <+: (before.receiveAppend append).entries := by
  cases change with
  | received => exact Or.inr (List.prefix_refl _)
  | @interrupted stopped disk failed =>
    cases disk with
    | unchanged | termAndVote =>
      simp [Node.afterFailedAppend] at failed
      exact Or.inl (failed.2 ▸ List.prefix_refl _)
    | cut => exact Or.inl (failed_cut_prefix failed)
    | suffix => exact Or.inr (failed_suffix_prefix failed)

private theorem AppendChange.log_unchanged_or_term {before after : Node} {append : Append}
    (change : AppendChange before append after) : after.entries = before.entries ∨ after.hard.term = append.term := by
  cases change with
  | received =>
    cases planned : (before.planReceive append).2 with
    | none => exact Or.inl (by simp [Node.receiveAppend, planned])
    | some _ => exact Or.inr (Node.receiveAppend_accepted_term planned)
  | interrupted failed => exact failed_append_preserves_log_or_sets_term failed

private theorem AppendChange.entries_of_ballot {before after : Node} {append : Append}
    (change : AppendChange before append after) (active : after.campaign = some campaign) :
    after.entries = before.entries := by
  cases change with
  | received => exact (before.receiveAppend_campaign_keeps_log append campaign active).2
  | interrupted failed => simp [failed_append_ends_campaign failed] at active

private theorem AppendChange.keeps_prefix {before after sender : Node} {append : Append}
    (change : AppendChange before append after) {prev count : Nat} {entries : List Entry}
    (made : sender.makeAppend append.sender append.recipient prev count = some append)
    (copied : entries <+: before.entries) (compatible : entries <+: sender.entries ∨ sender.entries <+: entries) :
    entries <+: after.entries := by
  cases change with
  | received => exact Node.receiveAppend_keeps_shared_prefix made copied compatible
  | interrupted failed => exact failed_append_keeps_shared_prefix made copied compatible failed

-- A failed append can leave a prefix of either log. Only a local write
-- introduces a record that was absent from both disk and the network.
private inductive DiskChanges (rules : Rules) (before after : Run) : Prop where
  | same : after.cluster.proposals = before.cluster.proposals →
      (∀ peer, (after.cluster.nodes peer).entries = (before.cluster.nodes peer).entries) → DiskChanges rules before after
  | localWrite {write : Proposal} : LocalWrite rules before after write → DiskChanges rules before after
  | append {append : Append} : after.cluster.proposals = before.cluster.proposals →
      Message.append append ∈ before.cluster.network →
      (∀ peer, peer ≠ append.recipient → (after.cluster.nodes peer).entries = (before.cluster.nodes peer).entries) →
      AppendChange (before.cluster.nodes append.recipient) append (after.cluster.nodes append.recipient) →
      DiskChanges rules before after

private def commitsThrough (records : List CommitRecord) (term : UInt64) : List CommitRecord :=
  records.filter fun record => record.term ≤ term

private theorem commitsThrough_subset {old next : List CommitRecord} {earlier later : UInt64}
    (keeps : old ⊆ next) (terms : earlier ≤ later) : commitsThrough old earlier ⊆ commitsThrough next later := by
  intro record member
  obtain ⟨past, term⟩ := List.mem_filter.mp member
  exact List.mem_filter.mpr ⟨keeps past, decide_eq_true (UInt64.le_trans (of_decide_eq_true term) terms)⟩

private def LearnedPrefix (commits : List CommitRecord) (node : Node) : Prop :=
  CommittedPrefix (commitsThrough commits node.hard.term) node.committed node.entries

private def DiskCommits (cluster : Cluster) : Prop :=
  ∀ peer, LearnedPrefix cluster.commits (cluster.nodes peer)

private def ReceivedCommits (cluster : Cluster) : Prop :=
  ∀ append, Message.append append ∈ cluster.network →
    LearnedPrefix cluster.commits ((cluster.nodes append.recipient).receiveAppend append)

private theorem DiskCommits.update {cluster : Cluster} (known : DiskCommits cluster) {peer : Peer} {node : Node}
    (changed : LearnedPrefix cluster.commits node) : DiskCommits (cluster.update peer node) := by
  intro id
  by_cases same : id = peer
  · simpa [Cluster.update, same] using changed
  · simpa [Cluster.update, same] using known id

private theorem Run.writeLocal_keeps_commits (run : Run) (peer : Peer) (command : Nat) (next : ReplicaState)
    (known : DiskCommits run.cluster) (term : (run.cluster.nodes peer).hard.term = next.hard.term) :
    DiskCommits (run.writeLocal peer command next).cluster :=
  known.update (peer := peer) (by
    unfold LearnedPrefix
    rw [← term]
    exact CommittedPrefix.extend (known peer) (List.prefix_append _ _))

private theorem Run.stop_clears_commit (run : Run) (peer : Peer) (known : DiskCommits run.cluster) :
    DiskCommits (run.stop peer).cluster :=
  known.update (by simp [LearnedPrefix, CommittedPrefix, Node.afterCrash])

-- An index can go back to zero when the replica stops and drops its ballot.
private def IndexProgress (before after : Cluster) : Prop :=
  ∀ peer, (before.nodes peer).committed ≤ (after.nodes peer).committed ∨
    (after.nodes peer).committed = 0 ∧ (after.nodes peer).campaign = none

private theorem Run.configuration_write {rules : Rules} {before after : Run} {peer command change result}
    (taken : before.configure rules peer command change result = some after) :
    DiskChanges rules before after ∧ after.cluster.commits = before.cluster.commits ∧
      (DiskCommits before.cluster → DiskCommits after.cluster) ∧ IndexProgress before.cluster after.cluster := by
  cases plan : before.planConfiguration rules peer command change with
  | none => simp [Run.configure, plan] at taken
  | some next =>
    have appended := (Run.configurationPlan plan).1
    have term := (appendMembership_preserves_vote appended).1
    obtain ⟨_, _, active, _, _, _⟩ := appendMembership_has_plan _ _ _ _ _ appended
    have leader : ∃ voters campaign won, (before.replica rules peer).role = .leader voters campaign won := by
      cases role : (before.replica rules peer).role <;> simp [activeMembership, role] at active
      exact ⟨_, _, _, rfl⟩
    have written := fun stops => before.wrote_local peer command next stops
      (by simpa only [Run.replica_hard] using term) leader (fun _ => ⟨change, next, plan⟩)
    have keep := fun known => before.writeLocal_keeps_commits peer command next known
      (by simpa only [Run.replica_hard] using term.symm)
    cases result with
    | synced =>
      simp [Run.configure, plan] at taken
      subst after
      obtain ⟨_, recorded⟩ := written false
      refine ⟨.localWrite recorded, rfl, keep, ?_⟩
      intro id
      by_cases same : id = peer <;> simp [Run.writeLocal, Cluster.recordProposal, Cluster.update, same]
    | failed survives =>
      cases survives <;> simp [Run.configure, plan] at taken <;> subst after
      · refine ⟨.same rfl ?_, rfl, before.stop_clears_commit peer, ?_⟩ <;> intro id <;>
          by_cases same : id = peer <;> simp [Run.stop, Cluster.update, Node.afterCrash, same]
      · obtain ⟨_, recorded⟩ := written true
        refine ⟨.localWrite recorded, rfl, fun known =>
          (before.writeLocal peer command next).stop_clears_commit peer (keep known), ?_⟩
        intro id
        by_cases same : id = peer <;> simp [Run.writeLocal, Cluster.recordProposal, Run.stop, Cluster.update, Node.afterCrash, same]

private structure StepWrites (rules : Rules) (before after : Run) (event : Event) : Prop where
  disks : DiskChanges rules before after
  commits : ∀ record ∈ after.cluster.commits,
    record ∈ before.cluster.commits ∨
      event = .commit record.leader ∧ CommitChoice rules before record ∧ CommitAtWriter after record
  keeps_commits : before.cluster.commits ⊆ after.cluster.commits
  learns_commit : DiskCommits before.cluster → ReceivedCommits before.cluster → DiskCommits after.cluster
  index_progress : IndexProgress before.cluster after.cluster

private theorem StepWrites.proposals {rules : Rules} {before after : Run} {event : Event}
    (writes : StepWrites rules before after event) :
    after.cluster.proposals = before.cluster.proposals ∨ ∃ write, LocalWrite rules before after write := by
  cases writes.disks with
  | same proposals _ | append proposals _ _ _ => exact Or.inl proposals
  | localWrite written => exact Or.inr ⟨_, written⟩

private theorem StepWrites.noNewCommits {rules : Rules} {before after : Run} {event : Event}
    (disks : DiskChanges rules before after) (commits : after.cluster.commits = before.cluster.commits)
    (learns : DiskCommits before.cluster → ReceivedCommits before.cluster → DiskCommits after.cluster)
    (index : IndexProgress before.cluster after.cluster) : StepWrites rules before after event :=
  ⟨disks, fun _ member => Or.inl (commits ▸ member), commits ▸ List.Subset.refl _, learns, index⟩

private theorem StepWrites.unchanged {rules : Rules} {before after : Run} {event : Event}
    (proposals : after.cluster.proposals = before.cluster.proposals)
    (commits : after.cluster.commits = before.cluster.commits)
    (entries : ∀ peer, (after.cluster.nodes peer).entries = (before.cluster.nodes peer).entries)
    (terms : ∀ peer, (before.cluster.nodes peer).hard.term ≤ (after.cluster.nodes peer).hard.term)
    (index : ∀ peer, (after.cluster.nodes peer).committed = (before.cluster.nodes peer).committed ∨
      (after.cluster.nodes peer).committed = 0 ∧ (after.cluster.nodes peer).campaign = none) :
    StepWrites rules before after event := by
  refine .noNewCommits (.same proposals entries) commits ?_ ?_
  · intro known _ peer
    rcases index peer with same | ⟨cleared, _⟩
    · exact (known peer).carry (commitsThrough_subset (commits ▸ List.Subset.refl _) (terms peer))
        same (by rw [entries peer])
    · simp [LearnedPrefix, CommittedPrefix, cleared]
  · intro peer
    exact (index peer).imp (fun same => Nat.le_of_eq same.symm) id

private theorem Run.commit_keeps_commits {rules : Rules} {before after : Run} {peer : Peer}
    (taken : before.commit rules peer = some after) :
    before.cluster.commits ⊆ after.cluster.commits ∧ (DiskCommits before.cluster → DiskCommits after.cluster) ∧
      IndexProgress before.cluster after.cluster := by
  unfold Run.commit at taken
  dsimp only at taken
  split at taken
  · split at taken
    · contradiction
    · cases Option.some.inj taken
      let node := before.cluster.nodes peer
      let state := before.replica rules peer
      let index := commitAsLeader state (node.commitMatches peer) node.committed node.indexedTerms
      let committed := if node.committed < index then before.cluster.recordCommit peer index else before.cluster
      have keeps : before.cluster.commits ⊆ committed.commits := by
        unfold committed
        split
        · exact fun _ member => List.mem_cons_of_mem _ member
        · exact List.Subset.refl _
      have learns (known : DiskCommits before.cluster) : DiskCommits committed := by
        unfold committed
        split
        · rename_i advanced
          obtain ⟨_, _, current, _⟩ := commitAsLeader_has_certificate _ _ _ _ advanced
          obtain ⟨⟨entry, offset⟩, atIndex, equal⟩ := List.mem_map.mp current
          have present := (List.mk_mem_zipIdx_iff_le_and_getElem?_sub.mp atIndex).2
          have position := (Prod.mk.inj equal).1
          have within : index ≤ node.entries.length := by
            have fits := (List.getElem?_eq_some_iff.mp present).choose
            omega
          intro id positive
          by_cases same : id = peer
          · subst id
            refine ⟨_, List.mem_filter.mpr ⟨List.mem_cons_self, ?_⟩, ?_, ?_⟩
            · simp [Cluster.recordCommit, Cluster.update]
            · have lower : index ≤ min index (before.cluster.nodes peer).entries.length :=
                Nat.le_min.mpr ⟨Nat.le_refl _, within⟩
              simpa [Cluster.recordCommit, Cluster.update] using lower
            · simpa [Cluster.recordCommit, Cluster.update, List.take_take] using List.take_prefix index node.entries
          · exact CommittedPrefix.carry (known id)
              (commitsThrough_subset (fun _ member => List.mem_cons_of_mem _ member)
                (by simp [Cluster.recordCommit, Cluster.update, same]))
              (by simp [Cluster.recordCommit, Cluster.update, same])
              (by simp [Cluster.recordCommit, Cluster.update, same]) positive
        · exact known
      have advances (id : Peer) : (before.cluster.nodes id).committed ≤ (committed.nodes id).committed := by
        unfold committed
        split
        · rename_i advanced
          by_cases same : id = peer
          · subst id
            exact (by simpa [Cluster.recordCommit, Cluster.update] using Nat.le_of_lt advanced)
          · simp [Cluster.recordCommit, Cluster.update, same]
        · exact Nat.le_refl _
      split
      · refine ⟨keeps, fun known => (learns known).update (learns known peer), ?_⟩
        intro id
        exact Or.inl (by by_cases same : id = peer <;> simpa [Cluster.update, same] using advances id)
      · exact ⟨keeps, learns, fun id => Or.inl (advances id)⟩
  · contradiction

private theorem step_writes {rules : Rules} {before after : Run} {event : Event}
    (taken : step rules before event = some after) : StepWrites rules before after event := by
  have terms := fun peer => (step_progress taken peer).term
  cases event <;> simp only [step] at taken
  case commit peer =>
    obtain ⟨keeps, learns, advances⟩ := Run.commit_keeps_commits taken
    refine ⟨?_, ?_, keeps, fun known _ => learns known, advances⟩
    · cases role : (before.replica rules peer).role <;> simp [Run.commit, role] at taken
      obtain ⟨_, rfl⟩ := taken
      split <;> split <;> refine .same rfl ?_ <;> intro id <;> by_cases same : id = peer <;>
        simp [Cluster.recordCommit, Cluster.update, same]
    · intro record member
      by_cases older : record ∈ before.cluster.commits
      · exact Or.inl older
      · obtain ⟨rfl, choice, atWriter⟩ := Run.commit_choice taken member older
        exact Or.inr ⟨rfl, choice, atWriter⟩
  case start peer write =>
    have entries := fun id => congrArg Prod.fst (Run.start_keeps_disk_log taken id)
    cases online : (before.cluster.nodes peer).online with
    | false => simp [Run.start, online] at taken
    | true =>
      cases saved : writeCampaign (before.replica rules peer) rules.base (rules.slots (before.cluster.nodes peer))
          peer maxTerm write with
      | none => simp [Run.start, online, saved] at taken
      | some result =>
        cases live : result.live <;> simp [Run.start, online, saved, live] at taken <;> subst after <;>
          refine .unchanged rfl rfl entries terms ?_ <;> intro id <;> by_cases same : id = peer <;>
          simp [Run.saveBallot, Cluster.update, Node.afterCrash, same]
  case request =>
    obtain ⟨_, delivered, rfl⟩ := Run.request_result taken
    obtain ⟨proposals, commits⟩ := deliverVote_keeps_writes delivered
    exact .unchanged proposals commits (fun id => congrArg Prod.fst (deliverVote_keeps_disk_log delivered id)) terms
      (fun id => (deliverVote_log_and_commit delivered id).2)
  case reply slot =>
    have entries := fun id => congrArg Prod.fst (step_vote_keeps_disk_log (event := .reply slot) trivial taken id)
    obtain ⟨grant, _, rfl⟩ := Run.reply_result taken
    refine .unchanged rfl rfl entries terms ?_
    intro id
    by_cases same : id = grant.candidate <;> simp [Run.saveBallot, Cluster.update, same]
  case propose peer command =>
    cases admitted : before.admitProposal rules peer command <;>
      cases assigned : appendLocal (before.replica rules peer) maxTerm <;>
      simp [Run.propose, admitted, assigned] at taken
    subst after
    have term := (appendLocal_extends _ _ _ assigned).2.2.1
    have leader : ∃ voters campaign won, (before.replica rules peer).role = .leader voters campaign won := by
      cases role : (before.replica rules peer).role <;> simp [appendLocal, role] at assigned
      exact ⟨_, _, _, rfl⟩
    obtain ⟨_, recorded⟩ := before.wrote_local peer command _ false
      (by simpa only [Run.replica_hard] using term) leader
      (fun configuration => (configuration (Run.admitted_proposal_is_not_configuration admitted)).elim)
    refine .noNewCommits (.localWrite recorded) rfl (fun known _ =>
      before.writeLocal_keeps_commits peer command _ known (by simpa only [Run.replica_hard] using term.symm)) ?_
    intro id
    by_cases same : id = peer <;> simp [Run.writeLocal, Cluster.recordProposal, Cluster.update, same]
  case configure | failConfigure =>
    obtain ⟨disks, commits, learns, index⟩ := Run.configuration_write taken
    exact .noNewCommits disks commits (fun known _ => learns known) index
  case send peer recipient prev count =>
    cases role : (before.replica rules peer).role <;>
      cases packet : (before.cluster.nodes peer).makeAppend peer recipient prev count <;>
      simp [Run.send, role, packet] at taken
    obtain ⟨_, rfl⟩ := taken
    exact .unchanged rfl rfl (fun _ => rfl) terms (fun _ => Or.inl rfl)
  case append slot =>
    obtain ⟨cluster, received, rfl⟩ := Option.map_eq_some_iff.mp taken
    cases selected : before.cluster.network[slot]? with
    | none => simp [ClusterHistory.step, selected] at received
    | some packet =>
      cases packet with
      | append append =>
        cases online : (before.cluster.nodes append.recipient).online <;>
          simp [ClusterHistory.step, selected, online] at received
        subst cluster
        refine .noNewCommits (.append rfl (List.mem_of_getElem? selected) ?_ ?_) rfl ?_ ?_
        · intro id other
          simp [Cluster.handleAppend, Cluster.update, other]
        · simpa [Cluster.handleAppend, Cluster.update] using
            (@AppendChange.received (before.cluster.nodes append.recipient) append)
        · intro known received
          exact known.update (peer := append.recipient) (received append (List.mem_of_getElem? selected))
        · intro id
          by_cases same : id = append.recipient
          · subst id
            let node := before.cluster.nodes append.recipient
            refine Or.inl ?_
            simp only [Cluster.handleAppend, Cluster.update, ite_true]
            cases planned : (node.planReceive append).2 with
            | none =>
              change node.committed ≤ (node.receiveAppend append).committed
              simp [Node.receiveAppend, planned]
            | some edit =>
              rw [(Node.receiveAppend_committed planned).1]
              exact Nat.le_max_left ..
          · simp [Cluster.handleAppend, Cluster.update, same]
      | _ => simp [ClusterHistory.step, selected] at received
  case failAppend slot disk =>
    obtain ⟨_, received, rfl⟩ := Option.map_eq_some_iff.mp taken
    obtain ⟨append, _, selected, _, failed, rfl⟩ := failAppend_result received
    refine .noNewCommits (.append rfl (List.mem_of_getElem? selected) ?_ ?_) rfl ?_ ?_
    · intro id other
      simp [Cluster.update, other]
    · simpa [Cluster.update] using AppendChange.interrupted failed
    · intro known _
      exact known.update (by simp [LearnedPrefix, CommittedPrefix, failed_append_forgets_commit failed])
    · intro id
      by_cases same : id = append.recipient <;>
        simp [Cluster.update, same, failed_append_forgets_commit failed, failed_append_ends_campaign failed]
  case count slot =>
    cases selected : before.cluster.network[slot]? with
    | none => simp [Run.count, selected] at taken
    | some packet =>
      cases packet with
      | acknowledged append =>
        cases role : (before.replica rules append.sender).role <;> simp [Run.count, selected, role] at taken
        obtain ⟨_, rfl⟩ := taken
        refine .unchanged rfl rfl ?_ terms ?_ <;> intro id <;>
          by_cases same : id = append.sender <;> simp [Cluster.update, Node.recordMatch, same]
      | _ => simp [Run.count, selected] at taken
  case drop =>
    cases Option.some.inj taken
    exact .unchanged rfl rfl (fun _ => rfl) terms (fun _ => Or.inl rfl)
  case crash peer =>
    cases Option.some.inj taken
    refine .unchanged rfl rfl ?_ terms ?_ <;> intro id <;>
      by_cases same : id = peer <;> simp [Cluster.update, Node.afterCrash, same]
  case restart peer =>
    obtain ⟨_, opened, rfl⟩ := Option.map_eq_some_iff.mp taken
    simp only [ClusterHistory.step] at opened
    split at opened
    · contradiction
    · cases Option.some.inj opened
      refine .unchanged rfl rfl ?_ terms ?_ <;> intro id <;>
        by_cases same : id = peer <;> simp [Cluster.update, same]

private theorem StepWrites.keeps_proposals {rules : Rules} {before after : Run} {event : Event}
    (writes : StepWrites rules before after event) : before.cluster.proposals ⊆ after.cluster.proposals := by
  intro write member
  rcases writes.proposals with same | ⟨_, localWrite⟩
  · exact same ▸ member
  · rw [localWrite.added]
    exact List.mem_cons_of_mem _ member

theorem Continues.keeps_proposals {rules : Rules} {before after : Run}
    (later : Continues rules before after) : before.cluster.proposals ⊆ after.cluster.proposals := by
  induction later with
  | here => exact List.Subset.refl _
  | next _ _ taken ih => exact ih.trans (step_writes taken).keeps_proposals

private theorem Continues.local_write_after {rules : Rules} {earlier last : Run} {write : Proposal}
    (path : Continues rules earlier last) (absent : write ∉ earlier.cluster.proposals)
    (recorded : write ∈ last.cluster.proposals) :
    ∃ before after, Continues rules earlier before ∧ LocalWrite rules before after write := by
  induction path with
  | here => exact (absent recorded).elim
  | next prior _ taken known =>
    rcases (step_writes taken).proposals with same | ⟨_, written⟩
    · exact known (same ▸ recorded)
    · rw [written.added] at recorded
      rcases List.mem_cons.mp recorded with rfl | old
      · exact ⟨_, _, prior, written⟩
      · exact known old

/-- A replica with a live ballot has not moved its commit index backwards
since an earlier point in that ballot's term. -/
theorem Continues.commit_index_in_campaign {rules : Rules} {before after : Run}
    (path : Continues rules before after) (peer : Peer)
    (term : (before.cluster.nodes peer).hard.term = (after.cluster.nodes peer).hard.term)
    (active : (after.cluster.nodes peer).campaign.isSome = true) :
    (before.cluster.nodes peer).committed ≤ (after.cluster.nodes peer).committed := by
  induction path with
  | here => exact Nat.le_refl _
  | @next middle last prior event taken known =>
    have progress := step_progress taken peer
    have same := UInt64.le_antisymm progress.term (term ▸ (prior.progress peer).term)
    obtain ⟨campaign, saved⟩ := Option.isSome_iff_exists.mp active
    have priorActive := (progress.campaign same.symm campaign saved).1
    have earlier := known (term.trans same.symm) priorActive
    rcases (step_writes taken).index_progress peer with next | ⟨_, cleared⟩
    · exact Nat.le_trans earlier next
    · simp [cleared] at active

/-- The prefix known at the earlier point in the term is still covered
by the live ballot's commit index. -/
theorem Continues.commit_prefix_in_campaign {rules : Rules} {before after : Run}
    (path : Continues rules before after) (peer : Peer) {campaign : Campaign}
    (term : (before.cluster.nodes peer).hard.term = (after.cluster.nodes peer).hard.term)
    (active : (after.cluster.nodes peer).campaign = some campaign) :
    (before.cluster.nodes peer).entries.take (before.cluster.nodes peer).committed <+:
      (after.cluster.nodes peer).entries.take (after.cluster.nodes peer).committed := by
  have grows := ((path.progress peer).campaign term.symm campaign active).2
  have index := path.commit_index_in_campaign peer term (by simp [active])
  have within := (List.take_prefix (before.cluster.nodes peer).committed _).trans grows
  have length : ((before.cluster.nodes peer).entries.take (before.cluster.nodes peer).committed).length ≤
      (after.cluster.nodes peer).committed := Nat.le_trans (by simp [Nat.min_le_left]) index
  exact List.prefix_iff_eq_take.mpr (by rw [List.take_take, Nat.min_eq_left length, ← List.prefix_iff_eq_take.mp within])

/-- Each recorded commit stays in the history as replicas change. -/
theorem Continues.keeps_commits {rules : Rules} {before after : Run}
    (later : Continues rules before after) : before.cluster.commits ⊆ after.cluster.commits := by
  induction later with
  | here => exact List.Subset.refl _
  | next _ _ taken ih => exact ih.trans (step_writes taken).keeps_commits

private theorem Issued.carry {earlier later : List Proposal} {offset entry}
    (known : Issued earlier offset entry) (kept : earlier ⊆ later) : Issued later offset entry := by
  obtain ⟨write, member, index, record⟩ := known
  exact ⟨write, kept member, index, record⟩

private theorem entry_from_prefix {shorter longer : List Entry} {offset : Nat} {entry : Entry}
    (initial : shorter <+: longer) (present : shorter[offset]? = some entry) :
    longer[offset]? = some entry := by
  obtain ⟨within, equal⟩ := List.getElem?_eq_some_iff.mp present
  exact (List.prefix_iff_getElem?.mp initial offset within).trans (congrArg some equal)

private structure EntryOrigins (run : Run) : Prop where
  disk : ∀ peer offset entry, (run.cluster.nodes peer).entries[offset]? = some entry →
    Issued run.cluster.proposals offset entry
  queued : ∀ append, Message.append append ∈ run.cluster.network →
    ∀ offset entry, append.request.entries[offset]? = some entry →
      Issued run.cluster.proposals (append.request.prevIndex + offset) entry

private theorem EntryOrigins.step {rules : Rules} {before after : Run} {event : Event}
    (known : EntryOrigins before) (taken : Changing.step rules before event = some after) : EntryOrigins after := by
  have writes := step_writes taken
  have disk peer (offset : Nat) entry (present : (before.cluster.nodes peer).entries[offset]? = some entry) :=
    Issued.carry (known.disk peer offset entry present) writes.keeps_proposals
  constructor
  · intro peer offset entry present
    cases writes.disks with
    | same _ entries => exact disk peer offset entry (entries peer ▸ present)
    | @localWrite write recorded =>
      by_cases writer : peer = write.leader
      · subst peer
        rw [recorded.written, List.getElem?_append] at present
        split at present
        · exact disk write.leader offset entry (recorded.prior ▸ present)
        · have index : offset = write.prior.length := by
            obtain ⟨within, _⟩ := List.getElem?_eq_some_iff.mp present
            simp at within
            omega
          have equal : write.entry = entry := by simpa [index] using present
          exact ⟨write, recorded.added ▸ List.mem_cons_self, index.symm, equal⟩
      · exact disk peer offset entry (recorded.other peer writer ▸ present)
    | @append append _ queued other kept =>
      by_cases recipient : peer = append.recipient
      · subst peer
        rcases kept.entries_from with old | received
        · exact disk append.recipient offset entry (entry_from_prefix old present)
        · rcases Node.receiveAppend_entry_source (entry_from_prefix received present) with old | ⟨within, incoming⟩
          · exact disk append.recipient offset entry old
          · have origin := known.queued append queued (offset - append.request.prevIndex) entry incoming
            rw [Nat.add_sub_of_le within] at origin
            exact Issued.carry origin writes.keeps_proposals
      · exact disk peer offset entry (other peer recipient ▸ present)
  · intro append queued offset entry present
    cases packet_source taken queued with
    | queued old => exact Issued.carry (known.queued append old offset entry present) writes.keeps_proposals
    | append added =>
      obtain ⟨sent, _, _, _, _, made, network⟩ := Run.sent_append_source taken
      have equal := Message.append.inj (List.cons.inj (network.symm.trans added)).1
      cases equal
      exact disk _ _ _ (Node.makeAppend_entry_source made present)

private theorem Reached.entry_origins {rules : Rules} {run : Run} (reached : Reached rules run) : EntryOrigins run := by
  induction reached with
  | initial => exact ⟨by simp, by simp⟩
  | next _ _ taken ih => exact ih.step taken

/-- An entry in a live ballot's term was written by that replica. A
higher-term campaign starts with older entries. An append from another
leader cannot edit the log and keep the ballot live. -/
theorem Reached.live_term_entry_is_local {rules : Rules} {run : Run} (reached : Reached rules run)
    (peer : Peer) {campaign : Campaign} (active : (run.cluster.nodes peer).campaign = some campaign)
    {offset : Nat} {entry : Entry} (present : (run.cluster.nodes peer).entries[offset]? = some entry)
    (term : entry.term = (run.cluster.nodes peer).hard.term) :
    ∃ write ∈ run.cluster.proposals, write.leader = peer ∧ write.prior.length = offset ∧ write.entry = entry := by
  induction reached generalizing campaign with
  | initial => simp at active
  | @next before after prior event taken known =>
    have step := step_writes taken
    have progress := step_progress taken peer
    have earlier (old : (before.cluster.nodes peer).entries[offset]? = some entry) :
        ∃ write ∈ after.cluster.proposals, write.leader = peer ∧ write.prior.length = offset ∧ write.entry = entry := by
      have lower := (prior.disk_terms peer).past entry (List.mem_of_getElem? old)
      have same := UInt64.le_antisymm progress.term (term ▸ lower)
      obtain ⟨saved, priorActive⟩ := Option.isSome_iff_exists.mp (progress.campaign same.symm campaign active).1
      obtain ⟨write, member, writer, index, content⟩ := known priorActive old (term.trans same.symm)
      exact ⟨write, step.keeps_proposals member, writer, index, content⟩
    cases step.disks with
    | same _ entries => exact earlier (entries peer ▸ present)
    | @localWrite write recorded =>
      by_cases writer : peer = write.leader
      · subst peer
        rw [recorded.written, List.getElem?_append] at present
        split at present
        · exact earlier (recorded.prior ▸ present)
        · have index : offset = write.prior.length := by
            obtain ⟨within, _⟩ := List.getElem?_eq_some_iff.mp present
            simp at within
            omega
          exact ⟨write, recorded.added ▸ List.mem_cons_self, rfl, index.symm, by simpa [index] using present⟩
      · exact earlier (recorded.other peer writer ▸ present)
    | @append append _ _ other change =>
      by_cases recipient : peer = append.recipient
      · subst peer
        exact earlier (change.entries_of_ballot active ▸ present)
      · exact earlier (other peer recipient ▸ present)

/-- Every durable record comes from an original write at the same
index. This includes records copied by an append whose sync failed. -/
theorem Reached.disk_entry_origin {rules : Rules} {run : Run} (reached : Reached rules run)
    {peer : Peer} {offset : Nat} {entry : Entry} (present : (run.cluster.nodes peer).entries[offset]? = some entry) :
    Issued run.cluster.proposals offset entry :=
  reached.entry_origins.disk peer offset entry present

/-- An append in flight names original writes even if its sender has
since stopped or changed its log. -/
theorem Reached.queued_entry_origin {rules : Rules} {run : Run} (reached : Reached rules run)
    {append : Append} (queued : Message.append append ∈ run.cluster.network)
    {offset : Nat} {entry : Entry} (present : append.request.entries[offset]? = some entry) :
    Issued run.cluster.proposals (append.request.prevIndex + offset) entry :=
  reached.entry_origins.queued append queued offset entry present

private structure PrefixOrigins (run : Run) : Prop where
  disk : ∀ peer, Traces run.cluster.proposals (run.cluster.nodes peer).entries
  queued : ∀ append, Message.append append ∈ run.cluster.network →
    ∃ source, Traces run.cluster.proposals source ∧ BatchSource append source ∧
      CommittedPrefix (commitsThrough run.cluster.commits append.term) append.request.leaderCommit source
  commits : DiskCommits run.cluster

private theorem PrefixOrigins.received {run : Run} (known : PrefixOrigins run)
    (unique : UniqueWrites run.cluster.proposals) {append : Append} (queued : Message.append append ∈ run.cluster.network) :
    let node := run.cluster.nodes append.recipient
    Traces run.cluster.proposals (node.receiveAppend append).entries ∧
      LearnedPrefix run.cluster.commits (node.receiveAppend append) := by
  let node := run.cluster.nodes append.recipient
  obtain ⟨source, senderLog, batch, advertised⟩ := known.queued append queued
  have receiverLog := known.disk append.recipient
  have accepted (edit : AppendEdit) (planned : (node.planReceive append).2 = some edit) :=
    Node.accepted_batch batch (Traces.agree unique receiverLog senderLog) planned
  have kept := CommittedPrefix.carry (known.commits append.recipient)
    (commitsThrough_subset (List.Subset.refl _) (node.receiveAppend_preserves_vote append).1) rfl rfl
  cases planned : (node.planReceive append).2 with
  | none =>
    simp only [Node.receiveAppend, show ((run.cluster.nodes append.recipient).planReceive append).2 = none from planned,
      LearnedPrefix, Option.elim] at ⊢ kept
    exact ⟨receiverLog, kept⟩
  | some edit =>
    refine ⟨?_, Node.receiveAppend_knows_commit kept ((Node.receiveAppend_accepted_term planned).symm ▸ advertised)
      (fun edit planned => (accepted edit planned).covered)⟩
    rcases (accepted edit planned).origin with old | replacement
    · exact old.symm ▸ receiverLog
    · exact traces_of_prefix senderLog replacement

private theorem PrefixOrigins.step {rules : Rules} {before after : Run} {event : Event}
    (known : PrefixOrigins before) (taken : Changing.step rules before event = some after)
    (unique : UniqueWrites before.cluster.proposals) : PrefixOrigins after := by
  have writes := step_writes taken
  have disk := fun peer => (known.disk peer).carry writes.keeps_proposals
  constructor
  · intro peer
    cases writes.disks with
    | same _ entries => exact (entries peer).symm ▸ disk peer
    | @localWrite write recorded =>
      by_cases writer : peer = write.leader
      · subst peer
        rw [recorded.added, recorded.written]
        exact Traces.append_write write (recorded.prior.symm ▸ known.disk write.leader)
      · exact (recorded.other peer writer).symm ▸ disk peer
    | @append append _ queued other kept =>
      by_cases recipient : peer = append.recipient
      · subst peer
        rcases kept.entries_from with old | received
        · exact traces_of_prefix (disk append.recipient) old
        · exact traces_of_prefix ((known.received unique queued).1.carry writes.keeps_proposals) received
      · exact (other peer recipient).symm ▸ disk peer
  · intro append queued
    cases packet_source taken queued with
    | queued old =>
      obtain ⟨source, log, batch, advertised⟩ := known.queued append old
      exact ⟨source, log.carry writes.keeps_proposals, batch,
        advertised.carry (commitsThrough_subset writes.keeps_commits (UInt64.le_refl _)) rfl rfl⟩
    | append added =>
      obtain ⟨sent, _, _, _, _, made, network⟩ := Run.sent_append_source taken
      have equal := Message.append.inj (List.cons.inj (network.symm.trans added)).1
      cases equal
      obtain ⟨_, _, term, boundary, batch⟩ := Node.makeAppend_source made
      refine ⟨_, disk _, ⟨boundary, _, batch⟩, ?_⟩
      rw [Node.makeAppend_advertises_commit made, term]
      exact CommittedPrefix.carry (known.commits _)
        (commitsThrough_subset writes.keeps_commits (UInt64.le_refl _)) rfl rfl
  · exact writes.learns_commit known.commits (fun _ queued => (known.received unique queued).2)

private theorem Reached.prefix_origins {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) : PrefixOrigins run := by
  induction reached with
  | initial => exact ⟨by simp [Traces], by simp, by simp [DiskCommits, LearnedPrefix, CommittedPrefix]⟩
  | next _ _ taken ih =>
    have prior := unique.of_subset (step_writes taken).keeps_proposals
    exact (ih prior).step taken prior

/-- Under original-write uniqueness, an index learned from a successful
append names part of a leader commit with the same records on this disk. -/
theorem Reached.node_commit_has_prefix {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) (peer : Peer) :
    CommittedPrefix run.cluster.commits (run.cluster.nodes peer).committed (run.cluster.nodes peer).entries :=
  CommittedPrefix.carry ((reached.prefix_origins unique).commits peer) (fun _ member => (List.mem_filter.mp member).1) rfl rfl

/-- A replica learns commits only from leaders in its term or an older
term. The part it learned can end before the end of the leader commit. -/
theorem Reached.learned_commit_term {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) (peer : Peer)
    (positive : 0 < (run.cluster.nodes peer).committed) :
    let node := run.cluster.nodes peer
    ∃ record ∈ run.cluster.commits, record.term ≤ node.hard.term ∧
      node.committed ≤ record.entries.length ∧ record.entries.take node.committed <+: node.entries := by
  obtain ⟨record, member, fits, covers⟩ := (reached.prefix_origins unique).commits peer positive
  obtain ⟨recorded, term⟩ := List.mem_filter.mp member
  exact ⟨record, recorded, of_decide_eq_true term, fits, covers⟩

/-- If a term and offset name one writer's entry throughout the run,
then the disk logs with that term and offset share the full prefix.
The premise concerns original writes, including writes lost from disk. -/
theorem Reached.log_matching_of_unique_writes {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) (a b : Peer) :
    TermPrefixesAgree (run.cluster.nodes a).entries (run.cluster.nodes b).entries :=
  Traces.agree unique ((reached.prefix_origins unique).disk a) ((reached.prefix_origins unique).disk b)

/-- Under the original-write uniqueness premise, the matched index
identifies the whole leader prefix on the follower's disk at acceptance.
The follower's current disk need not still contain it. -/
theorem Reached.match_score_has_prefix {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) (leader voter : Peer) {campaign : Campaign}
    (active : (run.cluster.nodes leader).campaign = some campaign)
    (positive : 0 < (run.cluster.nodes leader).matchIndex voter) :
    ∃ written, Reached rules written ∧ Continues rules written run ∧
      (written.cluster.nodes voter).hard.term = (run.cluster.nodes leader).hard.term ∧
      (run.cluster.nodes leader).entries.take ((run.cluster.nodes leader).matchIndex voter) <+:
        (written.cluster.nodes voter).entries := by
  obtain ⟨_, _, written, slot, append, count, _, saved, accepted, later, _, _, term, score,
    senderEnd, followerEnd, followerTerm⟩ := reached.match_score_follows_reply leader voter active positive
  have path := (Continues.next accepted (.count slot) count).trans later
  have trace := (saved.prefix_origins (unique.of_subset path.keeps_proposals)).disk voter
  have agree := Traces.agree unique ((reached.prefix_origins unique).disk leader) (trace.carry path.keeps_proposals)
  have prefixEq := agree.through append.through (append.request.endTerm Entry.term) senderEnd followerEnd
  refine ⟨written, saved, path, followerTerm.trans term, ?_⟩
  rw [← score, prefixEq]
  exact List.take_prefix _ _

private def WrittenPrefix (write : Proposal) : List Entry := write.prior ++ [write.entry]

private structure WriteIndexes (run : Run) : Prop where
  atWriter : ∀ write ∈ run.cluster.proposals, write.AtWriter (run.cluster.nodes write.leader)
  ordered : ∀ a ∈ run.cluster.proposals, ∀ b ∈ run.cluster.proposals,
    a.leader = b.leader → a.entry.term = b.entry.term → a.prior.length ≤ b.prior.length →
    WrittenPrefix a <+: WrittenPrefix b

private theorem WriteIndexes.step {rules : Rules} {before after : Run} {event : Event}
    (known : WriteIndexes before) (taken : Changing.step rules before event = some after) : WriteIndexes after := by
  have carry := fun write member => (known.atWriter write member).advance (step_progress taken write.leader)
  rcases (step_writes taken).proposals with same | ⟨new, written⟩
  · exact ⟨fun write member => carry write (same ▸ member), same.symm ▸ known.ordered⟩
  have grows : ∀ old ∈ before.cluster.proposals, old.leader = new.leader → old.entry.term = new.entry.term →
      WrittenPrefix old <+: new.prior := by
    intro old member writer term
    have prior := known.atWriter old member
    rw [writer] at prior
    rw [written.prior]
    obtain ⟨_, campaign, active, _⟩ := written.campaign
    exact prior.2 (term.trans written.term) (by simp [active])
  refine ⟨?_, ?_⟩
  · intro write member
    rw [written.added] at member
    rcases List.mem_cons.mp member with rfl | old
    · simp [Proposal.AtWriter, written.durableTerm, written.written]
    · exact carry write old
  · rw [written.added]
    intro a first b second writer term position
    rcases List.mem_cons.mp first with rfl | oldA <;> rcases List.mem_cons.mp second with rfl | oldB
    · exact List.prefix_refl _
    · have length := (grows b oldB writer.symm term.symm).length_le
      simp [WrittenPrefix] at length
      omega
    · exact (grows a oldA writer term).trans (List.prefix_append _ _)
    · exact known.ordered a oldA b oldB writer term position

private theorem Reached.write_indexes {rules : Rules} {run : Run} (reached : Reached rules run) : WriteIndexes run := by
  induction reached with
  | initial => exact ⟨by simp, by simp⟩
  | next _ _ taken ih => exact ih.step taken

/-- A live campaign still has its original entries at their written
indices. Losing the ballot ends this promise even if the term stays. -/
theorem Reached.write_prefix_at_live_campaign {rules : Rules} {run : Run} (reached : Reached rules run)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals)
    (term : write.entry.term = (run.cluster.nodes write.leader).hard.term)
    (active : (run.cluster.nodes write.leader).campaign.isSome = true) :
    write.prior ++ [write.entry] <+: (run.cluster.nodes write.leader).entries :=
  (reached.write_indexes.atWriter write recorded).2 term active

/-- A queued append from the same writer in the same term names a log
comparable to the original write. A message sent before the write names
an earlier part of the prefix. A send after the write includes it. -/
theorem Reached.queued_append_compares_writer_prefix_along {rules : Rules} {run last : Run} (reached : Reached rules run)
    (history : Continues rules run last) {append : Append} (queued : Message.append append ∈ run.cluster.network)
    {write : Proposal} (recorded : write ∈ last.cluster.proposals)
    (writer : append.sender = write.leader) (term : append.term = write.entry.term) :
    ∃ before, Reached rules before ∧ Continues rules before run ∧
      (∃ prev count, (before.cluster.nodes append.sender).makeAppend append.sender append.recipient prev count = some append) ∧
      (write.prior ++ [write.entry] <+: (before.cluster.nodes append.sender).entries ∨
        (before.cluster.nodes append.sender).entries <+: write.prior ++ [write.entry]) := by
  obtain ⟨before, _, _, _, atSend, later, ⟨prev, count, sent, made⟩, _, _, _, _⟩ :=
    reached.queued_append_has_leader queued
  have path := (Continues.next .here _ sent).trans later
  have writerTerm := (Node.makeAppend_source made).2.2.1.symm.trans term
  refine ⟨before, atSend, path, ⟨prev, count, made⟩, ?_⟩
  by_cases had : write ∈ before.cluster.proposals
  · left
    rw [writer]
    have active : (before.cluster.nodes append.sender).campaign.isSome = true := by
      cases role : (before.replica rules append.sender).role <;> simp [step, Run.send, role] at sent
      have ballot := congrArg Role.ballot role
      rw [Run.replica_ballot] at ballot
      cases saved : (before.cluster.nodes append.sender).campaign <;> simp [saved, Role.ballot] at ballot ⊢
    exact atSend.write_prefix_at_live_campaign had (writer ▸ writerTerm.symm) (writer ▸ active)
  · right
    obtain ⟨atWrite, _, earlier, written⟩ := (path.trans history).local_write_after had recorded
    obtain ⟨_, active, live, _⟩ := written.campaign
    have same := written.term.symm.trans (writer ▸ writerTerm).symm
    have grows := ((earlier.progress write.leader).campaign same active live).2
    rw [← written.prior] at grows
    exact writer.symm ▸ grows.trans (List.prefix_append _ _)

theorem Reached.queued_append_compares_writer_prefix {rules : Rules} {run : Run} (reached : Reached rules run)
    {append : Append} (queued : Message.append append ∈ run.cluster.network)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals)
    (writer : append.sender = write.leader) (term : append.term = write.entry.term) :
    ∃ before, Reached rules before ∧ Continues rules before run ∧
      (∃ prev count, (before.cluster.nodes append.sender).makeAppend append.sender append.recipient prev count = some append) ∧
      (write.prior ++ [write.entry] <+: (before.cluster.nodes append.sender).entries ∨
        (before.cluster.nodes append.sender).entries <+: write.prior ++ [write.entry]) :=
  reached.queued_append_compares_writer_prefix_along .here queued recorded writer term

/-- A replay from the same writer cannot replace a prefix that it wrote
in this term. The receiver may not know its commit index yet. -/
theorem Reached.same_writer_append_keeps_prefix {rules : Rules} {run after : Run} (reached : Reached rules run)
    {append : Append} {slot : Nat} (selected : run.cluster.network[slot]? = some (.append append))
    (taken : step rules run (.append slot) = some after)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals)
    (writer : append.sender = write.leader) (term : append.term = write.entry.term)
    (copied : write.prior ++ [write.entry] <+: (run.cluster.nodes append.recipient).entries) :
    write.prior ++ [write.entry] <+: (after.cluster.nodes append.recipient).entries := by
  obtain ⟨_, _, _, ⟨_, _, made⟩, comparable⟩ :=
    reached.queued_append_compares_writer_prefix (List.mem_of_getElem? selected) recorded writer term
  have kept := Node.receiveAppend_keeps_shared_prefix made copied comparable
  cases online : (run.cluster.nodes append.recipient).online <;>
    simp [step, ClusterHistory.step, selected, online] at taken
  subst after
  simpa [Cluster.handleAppend, Cluster.update] using kept

/-- The prefix survives a replay that stops after the cut or leaves an
incomplete replacement suffix. No reply is needed for the argument. -/
theorem Reached.failed_same_writer_append_keeps_prefix {rules : Rules} {run after : Run} (reached : Reached rules run)
    {append : Append} {slot : Nat} {disk : AppendDisk} (selected : run.cluster.network[slot]? = some (.append append))
    (taken : step rules run (.failAppend slot disk) = some after)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals)
    (writer : append.sender = write.leader) (term : append.term = write.entry.term)
    (copied : write.prior ++ [write.entry] <+: (run.cluster.nodes append.recipient).entries) :
    write.prior ++ [write.entry] <+: (after.cluster.nodes append.recipient).entries := by
  obtain ⟨_, _, _, ⟨_, _, made⟩, comparable⟩ :=
    reached.queued_append_compares_writer_prefix (List.mem_of_getElem? selected) recorded writer term
  obtain ⟨_, failed, rfl⟩ := Option.map_eq_some_iff.mp taken
  obtain ⟨actual, _, queued, _, stopped, rfl⟩ := failAppend_result failed
  cases Message.append.inj (Option.some.inj (selected.symm.trans queued))
  simpa [Cluster.update] using failed_append_keeps_shared_prefix made copied comparable stopped

/-- Writes by one leader in one term extend the same log. -/
theorem Reached.same_writer_prefix_le {rules : Rules} {run : Run} (reached : Reached rules run)
    {a b : Proposal} (first : a ∈ run.cluster.proposals) (second : b ∈ run.cluster.proposals)
    (writer : a.leader = b.leader) (term : a.entry.term = b.entry.term) (index : a.prior.length ≤ b.prior.length) :
    a.prior ++ [a.entry] <+: b.prior ++ [b.entry] :=
  reached.write_indexes.ordered a first b second writer term index

/-- A single writer cannot reuse an index in its term. Uniqueness
across different writers still needs election safety. -/
theorem Reached.writes_same_writer_term_index {rules : Rules} {run : Run} (reached : Reached rules run)
    {a b : Proposal} (first : a ∈ run.cluster.proposals) (second : b ∈ run.cluster.proposals)
    (writer : a.leader = b.leader) (term : a.entry.term = b.entry.term) (index : a.prior.length = b.prior.length) :
    a = b := by
  have covers := reached.same_writer_prefix_le first second writer term (Nat.le_of_eq index)
  have sameLog := covers.eq_of_length (by simp [index])
  obtain ⟨prior, entry⟩ := List.append_inj' sameLog (by simp)
  cases a
  cases b
  simp_all

/-- Every original write follows a recorded win in the writer's term.
The log at the win is a prefix of the log before the write. -/
theorem Reached.write_has_winner {rules : Rules} {run : Run} (reached : Reached rules run)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals) :
    ∃ win ∈ run.wins, win.campaign.candidate = write.leader ∧ win.campaign.term = write.entry.term ∧
      win.entries <+: write.prior := by
  induction reached with
  | initial => simp at recorded
  | @next before after prior event taken ih =>
    have carry (member : write ∈ before.cluster.proposals) :
        ∃ win ∈ after.wins, win.campaign.candidate = write.leader ∧ win.campaign.term = write.entry.term ∧
          win.entries <+: write.prior := by
      obtain ⟨win, won, writer, term, log⟩ := ih member
      exact ⟨win, step_keeps_wins taken won, writer, term, log⟩
    rcases (step_writes taken).proposals with same | ⟨new, written⟩
    · exact carry (same ▸ recorded)
    · rw [written.added] at recorded
      rcases List.mem_cons.mp recorded with rfl | old
      · obtain ⟨voters, campaign, ballot, role⟩ := written.leader
        have active := congrArg Role.ballot role
        rw [Run.replica_ballot, Role.ballot] at active
        obtain ⟨saved, live, same⟩ := Option.map_eq_some_iff.mp active
        obtain ⟨configuration, rfl⟩ := Prod.mk.inj same
        obtain ⟨win, member, _, rfl, log⟩ := prior.live_winner write.leader live (configuration.symm ▸ ballot)
        have writer := (prior.grant_ledger.campaigns write.leader win.campaign live).1
        exact ⟨win, step_keeps_wins taken member, writer,
          (prior.ballots_at_term _ _ live).trans written.term.symm, written.prior.symm ▸ log⟩
      · exact carry old

/-- The original write used an elected ballot in the entry's term.
A later disk edit or stop cannot erase the votes behind the write. -/
theorem Reached.write_has_leader {rules : Rules} {run : Run} (reached : Reached rules run)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals) :
    ∃ voters campaign, campaign.candidate = write.leader ∧ campaign.term = write.entry.term ∧
      elected voters campaign = true ∧ GrantHistory.Supported run.cluster.grants campaign := by
  obtain ⟨win, member, writer, term, _⟩ := reached.write_has_winner recorded
  exact ⟨win.configuration, win.campaign, writer, term, reached.winning_quorum member⟩

/-- Once winners in a term agree, entries written in that term are
unique at each index. This covers writes that never made it into a reply. -/
theorem Reached.writes_unique_in_term {rules : Rules} {run : Run} (reached : Reached rules run) (term : UInt64)
    (agree : ∀ a ∈ run.wins, ∀ b ∈ run.wins, a.campaign.term = term → b.campaign.term = term →
      a.campaign.candidate = b.campaign.candidate)
    {first second : Proposal} (writtenA : first ∈ run.cluster.proposals) (writtenB : second ∈ run.cluster.proposals)
    (termA : first.entry.term = term) (termB : second.entry.term = term)
    (index : first.prior.length = second.prior.length) : first = second := by
  obtain ⟨a, wonA, writerA, atA, _⟩ := reached.write_has_winner writtenA
  obtain ⟨b, wonB, writerB, atB, _⟩ := reached.write_has_winner writtenB
  have writer := writerA.symm.trans ((agree a wonA b wonB (atA.trans termA) (atB.trans termB)).trans writerB)
  exact reached.writes_same_writer_term_index writtenA writtenB writer (termA.trans termB.symm) index

private theorem Reached.recorded_commit {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) :
    ∃ before after, Reached rules before ∧ Continues rules after run ∧
      step rules before (.commit record.leader) = some after ∧ CommitChoice rules before record ∧
      CommitAtWriter after record := by
  induction reached with
  | initial => simp at recorded
  | next prior event taken ih =>
    rcases (step_writes taken).commits record recorded with old | ⟨rfl, choice, atWriter⟩
    · obtain ⟨before, after, source, later, committed, choice, atWriter⟩ := ih old
      exact ⟨before, after, source, .next later event taken, committed, choice, atWriter⟩
    · exact ⟨_, _, prior, .here, taken, choice, atWriter⟩

/-- A live ballot still knows what its writer committed in that term. -/
theorem Reached.own_commit_in_live_campaign {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) {campaign : Campaign}
    (active : (run.cluster.nodes record.leader).campaign = some campaign)
    (term : (run.cluster.nodes record.leader).hard.term = record.term) :
    let node := run.cluster.nodes record.leader
    record.entries <+: node.entries.take node.committed := by
  obtain ⟨_, _, _, later, _, _, atWriter⟩ := reached.recorded_commit recorded
  obtain ⟨recordedTerm, _, recordedPrefix⟩ := atWriter
  exact recordedPrefix ▸ later.commit_prefix_in_campaign record.leader (recordedTerm.trans term.symm) active

/-- A configuration record, including one that survives an interrupted
local write, follows a planned change from a drained log. The commit
index here is the writer's knowledge at the write. -/
theorem Reached.configuration_write_drained {rules : Rules} {run : Run} (reached : Reached rules run)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals) {voters : Configuration}
    (decoded : (rules.decode write.entry.command).configuration = some voters) :
    ∃ before after event, Reached rules before ∧ step rules before event = some after ∧
      Continues rules after run ∧ after.cluster.proposals = write :: before.cluster.proposals ∧
      write.prior = (before.cluster.nodes write.leader).entries ∧
      write.entry.term = (before.cluster.nodes write.leader).hard.term ∧
      write.prior.length ≤ (before.cluster.nodes write.leader).committed ∧
      (before.cluster.nodes write.leader).campaign.isSome = true ∧
      ∃ change, planMembership (rules.membership (before.cluster.nodes write.leader))
        write.prior.length (write.prior.length + 1) change = some ⟨write.prior.length + 1, voters⟩ := by
  induction reached with
  | initial => simp at recorded
  | next prior event taken known =>
    rename_i before after
    cases (step_writes taken).proposals with
    | inl same =>
      obtain ⟨start, saved, writing, reachedStart, took, later, added, log, term, drained, active, planned⟩ :=
        known (same ▸ recorded)
      exact ⟨start, saved, writing, reachedStart, took, .next later event taken, added, log, term, drained, active, planned⟩
    | inr made =>
      obtain ⟨added, written⟩ := made
      rw [written.added] at recorded
      rcases List.mem_cons.mp recorded with rfl | old
      · obtain ⟨change, next, planned⟩ := written.planned (by simp [decoded])
        obtain ⟨appended, expected, expectedActive, expectedVoters⟩ := Run.configurationPlan planned
        obtain ⟨current, updated, active, target, index, plan⟩ := appendMembership_has_plan _ _ _ _ _ appended
        have votersEq := Option.some.inj (decoded.symm.trans expectedVoters)
        have updatedEq := Option.some.inj (expectedActive.symm.trans target)
        have tip := (prior.disk_tip write.leader).index
        have drained := congrArg UInt64.toNat (appendMembership_drains_log _ _ _ _ _ appended)
        rw [Run.replica_hard, tip, ← written.prior] at index drained
        rw [Run.activeMembership_from_disk active, drained, index, ← updatedEq] at plan
        have expectedPlan : expected = ⟨write.prior.length + 1, voters⟩ := by
          have position := (congrArg Membership.index updatedEq).trans index
          cases expected with
          | mk offset configuration =>
            change offset = write.prior.length + 1 at position
            change voters = configuration at votersEq
            rw [position, ← votersEq]

        obtain ⟨_, campaign, live, _⟩ := written.campaign
        refine ⟨before, after, event, prior, taken, .here, written.added, written.prior, written.term, ?_,
          Option.isSome_iff_exists.mpr ⟨campaign, live⟩, change, expectedPlan ▸ plan⟩
        rw [← drained, UInt64.toNat_ofNat']
        exact Nat.mod_le _ _
      · obtain ⟨start, saved, writing, reachedStart, took, later, added, log, term, drained, active, planned⟩ := known old
        exact ⟨start, saved, writing, reachedStart, took, .next later event taken, added, log, term, drained, active, planned⟩

/-- The source commit covers the drained log. A commit by the same
writer in the same term must be exactly that log. -/
structure DrainingCommit (write : Proposal) (record : CommitRecord) : Prop where
  term : record.term ≤ write.entry.term
  covers : write.prior <+: record.entries
  same_writer_term : record.leader = write.leader → record.term = write.entry.term → record.entries = write.prior

/-- A configuration with a nonempty prior log follows a leader commit
of that log. The replica that made the change may have learned the
commit from an append before it ran for election. -/
theorem Reached.configuration_write_after_commit {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) {write : Proposal} (recorded : write ∈ run.cluster.proposals)
    {voters : Configuration} (decoded : (rules.decode write.entry.command).configuration = some voters)
    (positive : 0 < write.prior.length) :
    ∃ before after event record, Reached rules before ∧ step rules before event = some after ∧
      Continues rules after run ∧ after.cluster.proposals = write :: before.cluster.proposals ∧
      record ∈ before.cluster.commits ∧ DrainingCommit write record := by
  obtain ⟨before, after, event, prior, taken, later, added, log, term, drained, active, _⟩ :=
    reached.configuration_write_drained recorded decoded
  have path := (Continues.next .here event taken).trans later
  obtain ⟨record, member, commitTerm, fits, covered⟩ := prior.learned_commit_term (unique.of_subset path.keeps_proposals)
    write.leader (Nat.lt_of_lt_of_le positive drained)
  rw [← log] at covered
  have available := covered.length_le
  rw [List.length_take_of_le fits] at available
  have same := Nat.le_antisymm available drained
  have committed := List.prefix_iff_eq_take.mp covered
  rw [List.length_take_of_le fits, same, List.take_length] at committed
  have includes : write.prior <+: record.entries := committed ▸ List.take_prefix _ _
  refine ⟨before, after, event, record, prior, taken, later, added, member, term.symm ▸ commitTerm, includes, ?_⟩
  intro writer sameTerm
  obtain ⟨campaign, live⟩ := Option.isSome_iff_exists.mp active
  have owns := prior.own_commit_in_live_campaign member (campaign := campaign) (writer.symm ▸ live)
    (writer.symm ▸ term.symm.trans sameTerm.symm)
  have priorLog : (before.cluster.nodes record.leader).entries.take (before.cluster.nodes record.leader).committed =
      write.prior := by
    rw [writer, ← log]
    exact List.take_of_length_le drained
  have covers : record.entries <+: write.prior := priorLog ▸ owns
  exact covers.eq_of_length (Nat.le_antisymm covers.length_le includes.length_le)

/-- Voters recovered from a full log are either the initial voters or
from a configuration write. The prefix before the write is empty or
was covered by a commit before the write could start. -/
def VotersFromCommit (rules : Rules) (run : Run) (entries : List Entry) (membership : Membership) : Prop :=
  membership = rules.base ∨
    ∃ write ∈ run.cluster.proposals,
      membership.index = write.prior.length + 1 ∧
      (rules.decode write.entry.command).configuration = some membership.configuration ∧
      write.prior ++ [write.entry] <+: entries ∧
      (∃ change, planMembership (rules.membership { entries := write.prior })
        write.prior.length (write.prior.length + 1) change = some membership) ∧
      (write.prior = [] ∨ ∃ record ∈ run.cluster.commits, DrainingCommit write record)

private theorem VotersFromCommit.take {rules : Rules} {run : Run} {entries : List Entry} {membership : Membership}
    (origin : VotersFromCommit rules run entries membership) (keep : Nat) (inside : membership.index ≤ keep) :
    VotersFromCommit rules run (entries.take keep) membership := by
  rcases origin with initial | ⟨write, member, index, decoded, copied, planned, prior⟩
  · exact Or.inl initial
  refine Or.inr ⟨write, member, index, decoded, ?_, planned, prior⟩
  apply List.prefix_of_prefix_length_le copied (List.take_prefix keep entries)
  have length := copied.length_le
  simp only [List.length_take, List.length_append, List.length_singleton] at length ⊢
  omega

private theorem VotersFromCommit.carry {rules : Rules} {before after : Run} {entries : List Entry} {membership : Membership}
    (origin : VotersFromCommit rules before entries membership) (path : Continues rules before after) :
    VotersFromCommit rules after entries membership := by
  rcases origin with initial | ⟨write, member, index, decoded, copied, planned, prior⟩
  · exact Or.inl initial
  refine Or.inr ⟨write, path.keeps_proposals member, index, decoded, copied, planned, ?_⟩
  rcases prior with empty | ⟨record, committed, drained⟩
  · exact Or.inl empty
  · exact Or.inr ⟨record, path.keeps_commits committed, drained⟩

/-- Trace the latest voters on disk to their write and its prior log.
This works for a replica that stopped before it learned any commits. -/
theorem Reached.disk_voters_from_commit {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) (peer : Peer) :
    VotersFromCommit rules run (run.cluster.nodes peer).entries (rules.membership (run.cluster.nodes peer)) := by
  let node := run.cluster.nodes peer
  cases scanned : MembershipLog.latest rules.base.index (rules.slots node) with
  | none => exact Or.inl (by simp [Rules.membership, MembershipLog.recover, node, scanned])
  | some membership =>
    have recovered : rules.membership node = membership := by simp [Rules.membership, MembershipLog.recover, scanned]
    obtain ⟨offset, index, slot⟩ := MembershipLog.latest_at_slot scanned
    simp only [Rules.slots, List.getElem?_map, Option.map_eq_some_iff] at slot
    obtain ⟨entry, present, decoded⟩ := slot
    obtain ⟨write, recorded, position, payload, prefixEq⟩ := (reached.prefix_origins unique).disk peer offset entry present
    change (rules.decode entry.command).configuration = some membership.configuration at decoded
    have configuration : (rules.decode write.entry.command).configuration = some membership.configuration := payload.symm ▸ decoded
    have offsetEq : membership.index = write.prior.length + 1 := by simpa [Rules.base, position] using index
    have same : (⟨write.prior.length + 1, membership.configuration⟩ : Membership) = membership := by
      cases membership
      simp_all
    obtain ⟨before, _, _, _, _, _, _, original, _, _, _, change, planned⟩ :=
      reached.configuration_write_drained recorded configuration
    rw [same] at planned
    have plan : planMembership (rules.membership { entries := write.prior })
        write.prior.length (write.prior.length + 1) change = some membership := by
      simpa only [Rules.membership, Rules.slots, original] using planned
    rw [show rules.membership (run.cluster.nodes peer) = membership from recovered]
    refine Or.inr ⟨write, recorded, offsetEq, configuration, prefixEq ▸ List.take_prefix _ _, ⟨change, plan⟩, ?_⟩
    by_cases empty : write.prior = []
    · exact Or.inl empty
    have positive : 0 < write.prior.length := List.length_pos_iff.mpr empty
    obtain ⟨_, _, event, record, _, taken, later, _, committed, drained⟩ :=
      reached.configuration_write_after_commit unique recorded configuration positive
    exact Or.inr ⟨record, ((Continues.next .here event taken).trans later).keeps_commits committed, drained⟩

/-- A configuration beyond the cut needs a majority side from the cut
if its drained log fits there. Such a write is the next change. -/
theorem VotersFromCommit.has_side_at_drained_cut {rules : Rules} {run : Run} {node : Node} {cut : List Entry}
    (origin : VotersFromCommit rules run node.entries (rules.membership node)) (shared : cut <+: node.entries)
    (covers : ∀ write ∈ run.cluster.proposals, (rules.membership node).index = write.prior.length + 1 →
      write.prior ++ [write.entry] <+: node.entries → cut.length ≤ write.prior.length →
      ∀ record ∈ run.cluster.commits, DrainingCommit write record → write.prior <+: cut) :
    (rules.membership node).configuration.HasSide (rules.membership { entries := cut }).configuration.transitionSide := by
  by_cases inside : (rules.membership node).index ≤ cut.length
  · have same : rules.membership { entries := cut } = rules.membership node := by
      have take := MembershipLog.recover_take (snapshot := rules.base) (log := rules.slots node)
        (keep := cut.length) (by simpa [Rules.slots] using shared.length_le)
        (by simpa [Rules.membership, Rules.base] using inside)
      simpa [Rules.membership, Rules.slots, ← List.map_take, (List.prefix_iff_eq_take.mp shared).symm] using take
    rw [same]
    exact Configuration.has_transition_side _
  rcases origin with initial | ⟨write, member, index, _, copied, ⟨change, planned⟩, prior⟩
  · exact (inside (by simp [initial, Rules.base])).elim
  have priorShared : write.prior <+: cut := by
    rcases prior with empty | ⟨record, committed, drained⟩
    · simp [empty]
    · exact covers write member index copied (by omega) record committed drained
  have lengths := priorShared.length_le
  have sameLength : write.prior.length = cut.length := by omega
  rw [← priorShared.eq_of_length sameLength]
  exact planMembership_keeps_transition_side _ _ _ _ change planned

/-- If a disk includes a prefix covering the commits through its latest
configuration term, its voters need one side from that prefix. -/
theorem VotersFromCommit.has_side_after {rules : Rules} {run : Run} {node : Node} {cut : List Entry}
    (origin : VotersFromCommit rules run node.entries (rules.membership node)) (shared : cut <+: node.entries)
    (covers : ∀ entry ∈ node.entries, ∀ record ∈ run.cluster.commits, record.term ≤ entry.term → record.entries <+: cut) :
    (rules.membership node).configuration.HasSide (rules.membership { entries := cut }).configuration.transitionSide :=
  origin.has_side_at_drained_cut shared fun write _ _ copied _ record committed drained =>
    drained.covers.trans (covers write.entry (copied.subset (by simp)) record committed drained.term)

private theorem exists_longest_common_prefix (a b : List Entry) :
    ∃ cut, cut <+: a ∧ cut <+: b ∧ ∀ shared, shared <+: a → shared <+: b → shared <+: cut := by
  induction a generalizing b with
  | nil => exact ⟨[], List.nil_prefix, List.nil_prefix, fun _ left _ => left⟩
  | cons first a ih =>
    cases b with
    | nil => exact ⟨[], List.nil_prefix, List.nil_prefix, fun _ _ right => right⟩
    | cons second b =>
      by_cases same : first = second
      · subst second
        obtain ⟨cut, left, right, maximal⟩ := ih b
        refine ⟨first :: cut, List.cons_prefix_cons.mpr ⟨rfl, left⟩, List.cons_prefix_cons.mpr ⟨rfl, right⟩, ?_⟩
        intro shared aHas bHas
        cases shared with
        | nil => exact List.nil_prefix
        | cons head tail =>
          obtain ⟨rfl, aTail⟩ := List.cons_prefix_cons.mp aHas
          exact List.cons_prefix_cons.mpr ⟨rfl, maximal tail aTail (List.cons_prefix_cons.mp bHas).2⟩
      · refine ⟨[], List.nil_prefix, List.nil_prefix, ?_⟩
        intro shared aHas bHas
        cases shared with
        | nil => exact List.nil_prefix
        | cons head tail =>
          have left := (List.cons_prefix_cons.mp aHas).1
          have right := (List.cons_prefix_cons.mp bHas).1
          exact (same (left.symm.trans right)).elim

/-- If each configuration beyond the common prefix was written after
draining a log that the other replica also has, the two quorums need
a majority of the same side. The origins may use different histories. -/
theorem VotersFromCommit.common_side {rules : Rules} {a b : Run} {left right : Node}
    (leftOrigin : VotersFromCommit rules a left.entries (rules.membership left))
    (rightOrigin : VotersFromCommit rules b right.entries (rules.membership right))
    (leftDrain : ∀ write ∈ a.cluster.proposals, (rules.membership left).index = write.prior.length + 1 →
      write.prior ++ [write.entry] <+: left.entries → ¬ write.prior ++ [write.entry] <+: right.entries →
      ∀ record ∈ a.cluster.commits, DrainingCommit write record → write.prior <+: right.entries)
    (rightDrain : ∀ write ∈ b.cluster.proposals, (rules.membership right).index = write.prior.length + 1 →
      write.prior ++ [write.entry] <+: right.entries → ¬ write.prior ++ [write.entry] <+: left.entries →
      ∀ record ∈ b.cluster.commits, DrainingCommit write record → write.prior <+: left.entries) :
    ∃ side, (rules.membership left).configuration.HasSide side ∧ (rules.membership right).configuration.HasSide side := by
  obtain ⟨cut, leftHas, rightHas, maximal⟩ := exists_longest_common_prefix left.entries right.entries
  have outside {write : Proposal} (past : cut.length ≤ write.prior.length)
      (aHas : write.prior ++ [write.entry] <+: left.entries)
      (bHas : write.prior ++ [write.entry] <+: right.entries) : False := by
    have length := (maximal _ aHas bHas).length_le
    simp only [List.length_append, List.length_singleton] at length
    omega

  refine ⟨(rules.membership { entries := cut }).configuration.transitionSide, ?_, ?_⟩
  · refine leftOrigin.has_side_at_drained_cut leftHas fun write member index copied past record committed drained => ?_
    exact maximal write.prior ((List.prefix_append _ _).trans copied)
      (leftDrain write member index copied (fun other => outside past copied other) record committed drained)
  · refine rightOrigin.has_side_at_drained_cut rightHas fun write member index copied past record committed drained => ?_
    exact maximal write.prior (rightDrain write member index copied (fun other => outside past other copied) record committed drained)
      ((List.prefix_append _ _).trans copied)

/-- Find the step that added a recorded commit, the current-term entry
it chose, and the quorum of scores under the voters on that leader's disk. -/
theorem Reached.commit_has_quorum {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) :
    ∃ before after, Reached rules before ∧ Continues rules after run ∧
      step rules before (.commit record.leader) = some after ∧ CommitChoice rules before record := by
  obtain ⟨before, after, source, later, committed, choice, _⟩ := reached.recorded_commit recorded
  exact ⟨before, after, source, later, committed, choice⟩

/-- A commit ends at a current-term entry written by that leader.
Find the original local write for the chosen prefix. -/
theorem CommitChoice.original_write {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) :
    ∃ write ∈ before.cluster.proposals, write.leader = record.leader ∧ write.entry.term = record.term ∧
      write.prior ++ [write.entry] = record.entries := by
  obtain ⟨campaign, active, _⟩ := choice.election
  obtain ⟨entry, present, term⟩ := choice.currentEntry
  obtain ⟨write, member, writer, offset, original⟩ :=
    reached.live_term_entry_is_local record.leader active present (term.trans choice.term.symm)
  have writeTerm := (congrArg Entry.term original).trans term
  have current : (before.cluster.nodes write.leader).campaign.isSome = true := by simp [writer, active]
  have kept := reached.write_prefix_at_live_campaign member (by rw [writer, choice.term, writeTerm]) current
  have positive := Nat.lt_of_le_of_lt (Nat.zero_le _) choice.advanced
  have length : (write.prior ++ [write.entry]).length = record.index := by
    simp only [List.length_append, List.length_singleton, offset]
    omega
  refine ⟨write, member, writer, writeTerm, ?_⟩
  exact (List.prefix_iff_eq_take.mp kept).trans (by rw [length, writer, ← choice.chosen])

theorem CommitChoice.entries_in_term {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) :
    ∀ entry ∈ record.entries, entry.term ≤ record.term := by
  intro entry present
  rw [choice.chosen] at present
  have member := (List.take_prefix record.index (before.cluster.nodes record.leader).entries).subset present
  exact choice.term ▸ (reached.disk_terms record.leader).past entry member

/-- A commit extends the starting log of the campaign that made it. -/
theorem CommitChoice.writer_win {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) :
    ∃ win ∈ before.wins, win.campaign.candidate = record.leader ∧ win.campaign.term = record.term ∧
      win.entries <+: record.entries := by
  obtain ⟨write, original, writer, term, chosen⟩ := choice.original_write reached
  obtain ⟨win, won, leader, round, log⟩ := reached.write_has_winner original
  exact ⟨win, won, leader.trans writer, round.trans term, chosen ▸ log.trans (List.prefix_append _ _)⟩

/-- An earlier commit by this writer in this term ends before the new
choice. The live ballot still knows the earlier prefix. -/
theorem CommitChoice.after_own_commit {rules : Rules} {before : Run} {record prior : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) (member : prior ∈ before.cluster.commits)
    (writer : prior.leader = record.leader) (term : prior.term = record.term) :
    prior.entries <+: record.entries ∧ prior.entries.length < record.entries.length := by
  let node := before.cluster.nodes record.leader
  obtain ⟨campaign, active, _⟩ := choice.election
  have owned : prior.entries <+: node.entries.take node.committed := by
    simpa only [writer, node] using reached.own_commit_in_live_campaign member (campaign := campaign)
      (writer.symm ▸ active) (writer.symm ▸ choice.term.trans term.symm)
  obtain ⟨entry, indexed, _⟩ := choice.currentEntry
  have atEnd := (List.getElem?_eq_some_iff.mp indexed).1
  have advanced : node.committed < record.index := choice.advanced
  have fits : record.index ≤ node.entries.length := by
    change record.index - 1 < node.entries.length at atEnd
    omega
  have shorter : prior.entries.length < record.entries.length := by
    have bound := owned.length_le
    rw [choice.chosen, List.length_take_of_le fits]
    rw [List.length_take] at bound
    exact Nat.lt_of_le_of_lt (Nat.le_trans bound (Nat.min_le_left _ _)) advanced
  exact ⟨List.prefix_of_prefix_length_le (owned.trans (List.take_prefix _ _))
    (choice.chosen.symm ▸ List.take_prefix _ _) (Nat.le_of_lt shorter), shorter⟩

/-- A write by this commit's leader in its term is comparable with the
chosen prefix, even if it occurred after the choice. -/
theorem CommitChoice.compare_own_write {rules : Rules} {before last : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) (path : Continues rules before last)
    {write : Proposal} (member : write ∈ last.cluster.proposals) (writer : write.leader = record.leader)
    (term : write.entry.term = record.term) :
    write.prior ++ [write.entry] <+: record.entries ∨ record.entries <+: write.prior ++ [write.entry] := by
  obtain ⟨chosenWrite, original, owner, round, chosen⟩ := choice.original_write reached
  have final := path.reached reached
  have stored := path.keeps_proposals original
  rcases Nat.le_total write.prior.length chosenWrite.prior.length with shorter | longer
  · exact Or.inl (chosen ▸ final.same_writer_prefix_le member stored (writer.trans owner.symm) (term.trans round.symm) shorter)
  · exact Or.inr (chosen ▸ final.same_writer_prefix_le stored member (owner.trans writer.symm) (round.trans term.symm) longer)

-- A configuration beyond the chosen index would be in the same term.
-- Its writer already committed through that index to drain its log.
private theorem CommitChoice.membership_within {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) :
    (rules.membership (before.cluster.nodes record.leader)).index ≤ record.index := by
  let node := before.cluster.nodes record.leader
  obtain ⟨entry, atEnd, endTerm⟩ := choice.currentEntry
  have existsEnd := (List.getElem?_eq_some_iff.mp atEnd).1
  have advances := choice.advanced
  change node.committed < record.index at advances
  change record.index - 1 < node.entries.length at existsEnd
  show (rules.membership node).index ≤ record.index
  cases scanned : MembershipLog.latest rules.base.index (rules.slots node) with
  | none =>
    unfold Rules.membership MembershipLog.recover
    rw [scanned]
    simp [Rules.base]
  | some membership =>
    have recovered : rules.membership node = membership := by simp [Rules.membership, MembershipLog.recover, scanned]
    obtain ⟨offset, index, slot⟩ := MembershipLog.latest_at_slot scanned
    simp only [Rules.slots, List.getElem?_map, Option.map_eq_some_iff] at slot
    obtain ⟨configuration, present, decoded⟩ := slot
    have position : membership.index = offset + 1 := by simpa [Rules.base] using index
    rw [recovered]
    by_cases kept : membership.index ≤ record.index
    · exact kept
    exfalso
    have higher : record.index - 1 < offset := by omega
    have terms := reached.disk_terms record.leader
    have lower := terms.term_le_of_before higher atEnd present
    have upper := terms.past configuration (List.mem_of_getElem? present)
    have term : configuration.term = node.hard.term := UInt64.le_antisymm upper (choice.term.trans endTerm.symm ▸ lower)
    obtain ⟨campaign, active, _⟩ := choice.election
    obtain ⟨write, member, writer, location, payload⟩ :=
      reached.live_term_entry_is_local record.leader active present term
    have voterRecord : (rules.decode write.entry.command).configuration = some membership.configuration :=
      payload.symm ▸ decoded
    obtain ⟨start, _, event, _, taken, later, _, _, writtenTerm, drained, _, _⟩ :=
      reached.configuration_write_drained member voterRecord
    have run := (Continues.next .here event taken).trans later
    have priorTerm : (start.cluster.nodes record.leader).hard.term = node.hard.term := by
      rw [← writer, ← writtenTerm, payload, term]
    have committed := run.commit_index_in_campaign record.leader priorTerm (by simp [active])
    rw [writer, location] at drained
    change (start.cluster.nodes record.leader).committed ≤ node.committed at committed
    omega

/-- The log through a commit has the voters that authorized it. -/
theorem CommitChoice.voters_in_prefix {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) :
    rules.membership { entries := record.entries } = rules.membership (before.cluster.nodes record.leader) := by
  let node := before.cluster.nodes record.leader
  obtain ⟨entry, atEnd, _⟩ := choice.currentEntry
  have existsEnd := (List.getElem?_eq_some_iff.mp atEnd).1
  have advances := choice.advanced
  change node.committed < record.index at advances
  change record.index - 1 < node.entries.length at existsEnd
  have fits : record.index ≤ node.entries.length := by omega
  have inside := choice.membership_within reached
  have same := MembershipLog.recover_take (snapshot := rules.base) (log := rules.slots node) (keep := record.index)
    (by simpa [Rules.slots] using fits) (by simpa [Rules.membership, Rules.base, node] using inside)
  simpa [choice.chosen, Rules.membership, Rules.slots, List.map_take] using same

/-- Trace the authorizing voters to a configuration write in the chosen
prefix. The commit that let the writer drain its prior log was already
recorded before this choice. -/
theorem CommitChoice.voters_from_commit {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (unique : UniqueWrites before.cluster.proposals) :
    VotersFromCommit rules before record.entries (rules.membership { entries := record.entries }) := by
  have origin := reached.disk_voters_from_commit unique record.leader
  rw [choice.voters_in_prefix reached, choice.chosen]
  exact origin.take record.index (choice.membership_within reached)

/-- A common prefix that has the prior commits through this choice
selects a side that the commit quorum must cover. -/
theorem CommitChoice.side_after_prior_commits {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (unique : UniqueWrites before.cluster.proposals) {cut : List Entry} (shared : cut <+: record.entries)
    (covers : ∀ prior ∈ before.cluster.commits, prior.entries <+: cut) :
    (rules.membership { entries := record.entries }).configuration.HasSide
      (rules.membership { entries := cut }).configuration.transitionSide :=
  (choice.voters_from_commit reached unique).has_side_after (node := { entries := record.entries }) shared
    (fun _ _ prior member _ => covers prior member)

theorem CommitChoice.prefix_quorum {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before) :
    replicated (rules.membership { entries := record.entries }).configuration
      ((before.cluster.nodes record.leader).commitMatches record.leader) record.index = true := by
  rw [choice.voters_in_prefix reached]
  exact choice.quorum

/-- A commit voter had the chosen prefix on disk in the leader's term
at or before the commit choice. Each voter can have a different witness. -/
def CommitCopy (rules : Rules) (before : Run) (record : CommitRecord) (voter : Peer) : Prop :=
  ∃ disk, Reached rules disk ∧ Continues rules disk before ∧
    (disk.cluster.nodes voter).hard.term = record.term ∧ record.entries <+: (disk.cluster.nodes voter).entries

theorem CommitChoice.durable_match {rules : Rules} {before : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (unique : UniqueWrites before.cluster.proposals) (voter : Peer)
    (matched : record.index ≤ (before.cluster.nodes record.leader).commitMatches record.leader voter) :
    CommitCopy rules before record voter := by
  by_cases self : voter = record.leader
  · subst voter
    refine ⟨before, reached, .here, choice.term, ?_⟩
    rw [choice.chosen]
    exact List.take_prefix _ _
  · have score := matched
    simp only [Node.commitMatches, self, ite_false] at score
    have positive := Nat.lt_of_le_of_lt (Nat.zero_le _) choice.advanced
    obtain ⟨campaign, active, _⟩ := choice.election
    obtain ⟨disk, saved, earlier, term, covered⟩ :=
      reached.match_score_has_prefix unique record.leader voter active (Nat.lt_of_lt_of_le positive score)
    refine ⟨disk, saved, earlier, term.trans choice.term, ?_⟩
    rw [choice.chosen]
    exact (List.take_prefix_take_left score).trans covered

/-- When each term and offset names one original write, every recorded
commit has a quorum that wrote the same prefix. The configuration is
from the leader's disk at the commit step, not its election. -/
theorem Reached.commit_prefix_has_quorum {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) {record : CommitRecord} (recorded : record ∈ run.cluster.commits) :
    ∃ before after, Reached rules before ∧ Continues rules after run ∧
      step rules before (.commit record.leader) = some after ∧ CommitChoice rules before record ∧
      ∀ voter, record.index ≤ (before.cluster.nodes record.leader).commitMatches record.leader voter →
        CommitCopy rules before record voter := by
  obtain ⟨before, after, prior, later, taken, choice⟩ := reached.commit_has_quorum recorded
  have path := (Continues.next .here (.commit record.leader) taken).trans later
  exact ⟨before, after, prior, later, taken, choice,
    choice.durable_match prior (unique.of_subset path.keeps_proposals)⟩

private theorem Continues.grant_added {rules : Rules} {earlier last : Run} {grant : Grant}
    (path : Continues rules earlier last) (absent : grant ∉ earlier.cluster.grants)
    (recorded : grant ∈ last.cluster.grants) :
    ∃ voting voted event, Continues rules earlier voting ∧
      step rules voting event = some voted ∧ Continues rules voted last ∧
      grant ∉ voting.cluster.grants ∧ grant ∈ voted.cluster.grants := by
  induction path with
  | here => exact (absent recorded).elim
  | next prior event taken known =>
    rename_i before after
    by_cases old : grant ∈ before.cluster.grants
    · obtain ⟨voting, voted, event, arrived, cast, later, missing, present⟩ := known old
      exact ⟨voting, voted, event, arrived, cast, .next later _ taken, missing, present⟩
    · exact ⟨before, after, event, prior, taken, .here, old, recorded⟩

/-- If the commit and a later-term election require a majority of the
same list, a shared voter wrote the committed prefix before voting. -/
theorem CommitChoice.shared_voter {rules : Rules} {before last : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (unique : UniqueWrites before.cluster.proposals) (path : Continues rules before last)
    {win : Win} (won : win ∈ last.wins) (laterTerm : record.term < win.campaign.term)
    {side : List Peer} (commitSide : (rules.membership (before.cluster.nodes record.leader)).configuration.HasSide side)
    (electionSide : win.configuration.HasSide side) :
    ∃ voter ∈ side, voter ∈ win.campaign.votes ∧
      ∃ disk voting voted event, Reached rules disk ∧ Continues rules disk before ∧
        (disk.cluster.nodes voter).hard.term = record.term ∧ record.entries <+: (disk.cluster.nodes voter).entries ∧
        Continues rules disk voting ∧ step rules voting event = some voted ∧ Continues rules voted last ∧
        (⟨voter, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ voting.cluster.grants ∧
        (⟨voter, win.campaign.term, win.campaign.candidate⟩ : Grant) ∈ voted.cluster.grants := by
  obtain ⟨electedHere, supported⟩ := (path.reached reached).winning_quorum won
  obtain ⟨voter, member, matched, counted⟩ :=
    quorums_intersect_on _ _ side _ _ commitSide electionSide choice.quorum electedHere
  have voted := List.contains_iff_mem.mp counted
  obtain ⟨disk, saved, earlier, diskTerm, log⟩ := choice.durable_match reached unique voter (of_decide_eq_true matched)
  let grant : Grant := ⟨voter, win.campaign.term, win.campaign.candidate⟩
  have absent : grant ∉ disk.cluster.grants := by
    intro granted
    have held := saved.grant_ledger.durable grant granted
    rcases held with past | ⟨same, _⟩
    · exact (UInt64.lt_asymm laterTerm (diskTerm ▸ past)).elim
    · exact (UInt64.ne_of_lt laterTerm (same.trans diskTerm).symm).elim
  obtain ⟨voting, granted, event, arrived, cast, later, missing, present⟩ :=
    (earlier.trans path).grant_added absent (supported voter voted)
  exact ⟨voter, member, voted, disk, voting, granted, event, saved, earlier, diskTerm, log,
    arrived, cast, later, missing, present⟩

/-- The request can be made from a log comparable to the prefix. Either
that log includes the prefix or it ends earlier along the same prefix. -/
def AppendFitsPrefix (append : Append) (entries : List Entry) : Prop :=
  ∃ sender : Node, (∃ prev count, sender.makeAppend append.sender append.recipient prev count = some append) ∧
    (entries <+: sender.entries ∨ sender.entries <+: entries)

/-- A disk keeps a prefix while appends that can change it come from
compatible logs. Old requests and requests newer than the final disk
term cannot change that disk along this part of the history. -/
theorem Continues.keeps_voter_prefix {rules : Rules} {written last : Run}
    (path : Continues rules written last) (reached : Reached rules written) (voter : Peer) {entries : List Entry}
    (copied : entries <+: (written.cluster.nodes voter).entries)
    (compatible : ∀ atDisk, Reached rules atDisk → Continues rules atDisk last → ∀ append,
      Message.append append ∈ atDisk.cluster.network → append.recipient = voter →
      (written.cluster.nodes voter).hard.term ≤ append.term → append.term ≤ (last.cluster.nodes voter).hard.term →
      AppendFitsPrefix append entries) :
    entries <+: (last.cluster.nodes voter).entries := by
  induction path with
  | here => exact copied
  | @next before after prior event taken known =>
    have next := Continues.next .here event taken
    have progress := (step_progress taken voter).term
    have kept := known fun atDisk priorDisk toBefore append queued recipient lower upper =>
      compatible atDisk priorDisk (toBefore.trans next) append queued recipient lower (UInt64.le_trans upper progress)
    cases (step_writes taken).disks with
    | same _ entries => exact entries voter ▸ kept
    | @localWrite write written =>
      by_cases writer : voter = write.leader
      · subst voter
        rw [written.written, written.prior]
        exact kept.trans (List.prefix_append _ _)
      · exact written.other voter writer ▸ kept
    | @append append _ queued other changed =>
      by_cases recipient : append.recipient = voter
      · rw [← recipient] at kept ⊢
        rcases changed.log_unchanged_or_term with same | term
        · exact same ▸ kept
        have lower := ((prior.trans next).progress voter).term
        rw [← recipient, term] at lower
        have upper : append.term ≤ (after.cluster.nodes voter).hard.term := by
          rw [← recipient, term]
          exact UInt64.le_refl _
        obtain ⟨_, ⟨_, _, made⟩, comparable⟩ :=
          compatible before (prior.reached reached) next append queued recipient (recipient ▸ lower) upper
        exact changed.keeps_prefix made kept comparable
      · exact other voter (Ne.symm recipient) ▸ kept

/-- A vote does not write log records. If the prior copies survived
compatible appends, the prefix is still on disk at the vote. The vote
term caps the append terms that can affect that disk before the grant. -/
theorem Continues.keeps_prefix_until_grant {rules : Rules} {written voting voted : Run}
    (path : Continues rules written voting) (reached : Reached rules written) {event : Event}
    (cast : step rules voting event = some voted) {grant : Grant}
    (missing : grant ∉ voting.cluster.grants) (granted : grant ∈ voted.cluster.grants) {entries : List Entry}
    (copied : entries <+: (written.cluster.nodes grant.voter).entries)
    (compatible : ∀ atDisk, Reached rules atDisk → Continues rules atDisk voting →
      grant ∉ atDisk.cluster.grants → ∀ append,
      Message.append append ∈ atDisk.cluster.network → append.recipient = grant.voter →
      (written.cluster.nodes grant.voter).hard.term ≤ append.term → append.term ≤ grant.term →
      AppendFitsPrefix append entries) :
    entries <+: (voting.cluster.nodes grant.voter).entries ∧ entries <+: (voted.cluster.nodes grant.voter).entries := by
  obtain ⟨term, unchanged⟩ := vote_step_at_grant cast granted missing
  have upper := (step_progress cast grant.voter).term
  rw [term] at upper
  have kept := path.keeps_voter_prefix reached grant.voter copied (fun atDisk prior toVote append queued recipient low high =>
    compatible atDisk prior toVote (fun has => missing (toVote.grants_subset has)) append queued recipient low
      (UInt64.le_trans high upper))
  exact ⟨kept, unchanged ▸ kept⟩

/-- A shared voter still has the commit prefix when it casts the later
vote if the appends in between come from compatible logs. This checks
appends only from the commit term through the vote term and only while
that voter has yet to grant the vote. -/
theorem CommitChoice.shared_voter_keeps_prefix {rules : Rules} {before last : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (unique : UniqueWrites before.cluster.proposals) (path : Continues rules before last)
    {win : Win} (won : win ∈ last.wins) (laterTerm : record.term < win.campaign.term)
    {side : List Peer} (commitSide : (rules.membership (before.cluster.nodes record.leader)).configuration.HasSide side)
    (electionSide : win.configuration.HasSide side)
    (compatible : ∀ atDisk, Reached rules atDisk → Continues rules atDisk last → ∀ append,
      append.recipient ∈ side → append.recipient ∈ win.campaign.votes →
      (⟨append.recipient, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ atDisk.cluster.grants →
      Message.append append ∈ atDisk.cluster.network → record.term ≤ append.term → append.term ≤ win.campaign.term →
      AppendFitsPrefix append record.entries) :
    ∃ voter ∈ side, voter ∈ win.campaign.votes ∧
      ∃ voting voted event, Reached rules voting ∧ step rules voting event = some voted ∧ Continues rules voted last ∧
        (⟨voter, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ voting.cluster.grants ∧
        (⟨voter, win.campaign.term, win.campaign.candidate⟩ : Grant) ∈ voted.cluster.grants ∧
        record.entries <+: (voting.cluster.nodes voter).entries ∧ record.entries <+: (voted.cluster.nodes voter).entries := by
  obtain ⟨voter, member, counted, disk, voting, voted, event, saved, _, diskTerm, copied, arrived, cast, later, missing, granted⟩ :=
    choice.shared_voter reached unique path won laterTerm commitSide electionSide
  have toLast := (Continues.next .here event cast).trans later
  have kept := arrived.keeps_prefix_until_grant saved cast missing granted copied
    (fun atDisk prior toVote absent append queued recipient lower upper =>
      compatible atDisk prior (toVote.trans toLast) append (recipient ▸ member) (recipient ▸ counted)
        (recipient ▸ absent) queued (diskTerm ▸ lower) upper)
  exact ⟨voter, member, counted, voting, voted, event, arrived.reached saved, cast, later, missing, granted, kept⟩

/-! ## The voters and log that a winner started with -/

private structure WaitingBallot where
  configuration : Configuration
  term : UInt64
  entries : List Entry

-- Remember the ballot and its log while the candidate counts votes.
-- The list of votes can change without changing this view.
private def Run.waitingBallot (run : Run) (peer : Peer) : Option WaitingBallot := do
  let node := run.cluster.nodes peer
  let campaign ← node.campaign
  let configuration := run.startingVoters peer
  if elected configuration campaign then none else some ⟨configuration, campaign.term, node.entries⟩

private theorem Run.waitingBallot_of_candidate {rules : Rules} {run : Run} {peer configuration campaign}
    (role : (run.replica rules peer).role = .candidate configuration campaign) :
    run.waitingBallot peer = some ⟨configuration, campaign.term, (run.cluster.nodes peer).entries⟩ := by
  have active : (run.replica rules peer).role.ballot = some (configuration, campaign) := by simp [role, Role.ballot]
  rw [Run.replica_ballot] at active
  obtain ⟨saved, atDisk, equal⟩ := Option.map_eq_some_iff.mp active
  obtain ⟨voters, rfl⟩ := Prod.mk.inj equal
  simp [Run.waitingBallot, atDisk, voters, Run.candidate_waiting role]

private theorem Run.waitingBallot_of_leader {rules : Rules} {run : Run} {peer configuration campaign won}
    (role : (run.replica rules peer).role = .leader configuration campaign won) : run.waitingBallot peer = none := by
  have active : (run.replica rules peer).role.ballot = some (configuration, campaign) := by simp [role, Role.ballot]
  rw [Run.replica_ballot] at active
  obtain ⟨saved, atDisk, equal⟩ := Option.map_eq_some_iff.mp active
  obtain ⟨voters, rfl⟩ := Prod.mk.inj equal
  simp [Run.waitingBallot, atDisk, voters, won]

private theorem Run.waitingBallot_reads_disk {run : Run} {peer ballot}
    (waiting : run.waitingBallot peer = some ballot) :
    ∃ campaign, (run.cluster.nodes peer).campaign = some campaign ∧ elected (run.startingVoters peer) campaign ≠ true ∧
      ballot = ⟨run.startingVoters peer, campaign.term, (run.cluster.nodes peer).entries⟩ := by
  cases active : (run.cluster.nodes peer).campaign with
  | none => simp [Run.waitingBallot, active] at waiting
  | some campaign =>
    by_cases won : elected (run.startingVoters peer) campaign = true
    · simp [Run.waitingBallot, active, won] at waiting
    · exact ⟨campaign, rfl, won, by simpa [Run.waitingBallot, active, won] using waiting.symm⟩

private theorem Run.reply_keeps_waitingBallot {rules : Rules} {before after : Run} {slot peer ballot}
    (taken : before.reply rules slot = some after) (waiting : after.waitingBallot peer = some ballot) :
    before.waitingBallot peer = some ballot := by
  obtain ⟨grant, voters, prior, _, role, rfl⟩ := Run.reply_transition taken
  by_cases same : peer = grant.candidate
  · subst peer
    let state := before.replica rules grant.candidate
    let reply : VoteReply := ⟨grant.voter, grant.term, grant.term, true⟩
    let next := receiveVoteReply state reply
    change (before.saveBallot grant.candidate (before.cluster.nodes grant.candidate) next).waitingBallot
      grant.candidate = some ballot at waiting
    cases saved : next.role.ballot with
    | none => simp [Run.waitingBallot, Run.saveBallot, Cluster.update, saved] at waiting
    | some key =>
      obtain ⟨configuration, campaign⟩ := key
      obtain ⟨known, active, _, observed⟩ := Run.waitingBallot_reads_disk waiting
      change _ = some known at active
      simp [Run.saveBallot, Cluster.update, saved] at active
      subst known
      obtain ⟨old, source, round⟩ := receiveVoteReply_ballot_round saved
      rw [show state.role = .candidate voters prior from role, Role.ballot] at source
      obtain ⟨rfl, rfl⟩ := Prod.mk.inj (Option.some.inj source)
      rw [observed, Run.waitingBallot_of_candidate role]
      simp [Run.saveBallot, Cluster.update, saved, round]
  · simpa [Run.waitingBallot, Run.saveBallot, Cluster.update, same] using waiting

private theorem Run.start_other_waitingBallot {rules : Rules} {before after : Run} {peer id write ballot}
    (taken : before.start rules peer write = some after) (other : id ≠ peer)
    (waiting : after.waitingBallot id = some ballot) : before.waitingBallot id = some ballot := by
  cases online : (before.cluster.nodes peer).online with
  | false => simp [Run.start, online] at taken
  | true =>
    cases saved : writeCampaign (before.replica rules peer) rules.base (rules.slots (before.cluster.nodes peer))
        peer maxTerm write with
    | none => simp [Run.start, online, saved] at taken
    | some result =>
      cases live : result.live <;> simp [Run.start, online, saved, live] at taken <;> subst after <;>
        simpa [Run.waitingBallot, Run.saveBallot, Cluster.update, other] using waiting

private theorem step_waitingBallot_source {rules : Rules} {before after : Run} {event : Event} {peer ballot}
    (taken : step rules before event = some after) (waiting : after.waitingBallot peer = some ballot) :
    before.waitingBallot peer = some ballot ∨ ∃ write, event = .start peer write := by
  by_cases start : ∃ starter write, event = .start starter write
  · obtain ⟨starter, write, rfl⟩ := start
    by_cases same : peer = starter
    · subst starter
      exact Or.inr ⟨write, rfl⟩
    · exact Or.inl (Run.start_other_waitingBallot taken same waiting)
  by_cases reply : ∃ slot, event = .reply slot
  · obtain ⟨slot, rfl⟩ := reply
    exact Or.inl (Run.reply_keeps_waitingBallot taken waiting)
  obtain ⟨campaign, active, notWon, rfl⟩ := Run.waitingBallot_reads_disk waiting
  obtain ⟨prior, voters⟩ := step_nonballot_keeps_campaign taken peer active
    (fun starter write equal => start ⟨starter, write, equal⟩) (fun slot equal => reply ⟨slot, equal⟩)
  have noQuorum : elected (before.startingVoters peer) campaign ≠ true := voters ▸ notWon
  have entries : (after.cluster.nodes peer).entries = (before.cluster.nodes peer).entries := by
    cases (step_writes taken).disks with
    | same _ entries => exact entries peer
    | @localWrite write recorded =>
      by_cases same : peer = write.leader
      · subst peer
        obtain ⟨_, _, _, role⟩ := recorded.leader
        have leading := Run.waitingBallot_of_leader role
        simp [Run.waitingBallot, prior, noQuorum] at leading
      · exact recorded.other peer same
    | @append append _ _ other changed =>
      by_cases same : peer = append.recipient
      · subst peer
        exact changed.entries_of_ballot active
      · exact other peer same
  exact Or.inl (by simp [Run.waitingBallot, prior, noQuorum, voters, entries])

private theorem Reached.waitingBallot_start {rules : Rules} {run : Run} (reached : Reached rules run)
    {peer ballot} (waiting : run.waitingBallot peer = some ballot) :
    ∃ before started, Reached rules before ∧ Continues rules started run ∧
      step rules before (.start peer .written) = some started ∧
      ballot.configuration = (rules.membership (before.cluster.nodes peer)).configuration ∧
      ballot.entries = (before.cluster.nodes peer).entries ∧ (started.cluster.nodes peer).hard.term = ballot.term := by
  induction reached with
  | initial => simp [Run.waitingBallot] at waiting
  | next prior event taken ih =>
    rename_i before after
    rcases step_waitingBallot_source taken waiting with old | ⟨write, rfl⟩
    · obtain ⟨origin, started, reachable, path, source, voters, entries, term⟩ := ih old
      exact ⟨origin, started, reachable, .next path event taken, source, voters, entries, term⟩
    · obtain ⟨campaign, active, _, rfl⟩ := Run.waitingBallot_reads_disk waiting
      have ballot : (after.replica rules peer).role.ballot = some (after.startingVoters peer, campaign) := by
        simp [Run.replica_ballot, active]
      obtain ⟨rfl, voters, _⟩ := Run.started_uses_disk_voters taken ballot
      have entries : (after.cluster.nodes peer).entries = (before.cluster.nodes peer).entries :=
        congrArg Prod.fst (Run.start_keeps_disk_log taken peer)
      have term := (Reached.next prior (.start peer .written) taken).ballots_at_term peer campaign active
      exact ⟨before, after, prior, .here, taken, voters, entries, term.symm⟩

private theorem Reached.waitingBallot_at_term {rules : Rules} {run : Run} (reached : Reached rules run)
    {peer ballot} (waiting : run.waitingBallot peer = some ballot) :
    ballot.term = (run.cluster.nodes peer).hard.term := by
  obtain ⟨campaign, active, _, rfl⟩ := Run.waitingBallot_reads_disk waiting
  exact reached.ballots_at_term peer campaign active

private theorem Run.start_waitingBallot_synced {rules : Rules} {before after : Run} {peer write ballot}
    (taken : before.start rules peer write = some after) (waiting : after.waitingBallot peer = some ballot) :
    write = .written := by
  obtain ⟨campaign, active, _, _⟩ := Run.waitingBallot_reads_disk waiting
  have saved : (after.replica rules peer).role.ballot = some (after.startingVoters peer, campaign) := by
    simp [Run.replica_ballot, active]
  exact (Run.started_uses_disk_voters taken saved).1

private theorem Reached.request_reads_waiting_log {rules : Rules} {run : Run} (reached : Reached rules run)
    {voter request ballot} (queued : Message.request voter request ∈ run.cluster.network)
    (waiting : run.waitingBallot request.candidate = some ballot) (term : request.term = ballot.term) :
    request.lastLogTerm = (ballot.entries.map Entry.term).getLastD 0 ∧
      request.lastLogIndex.toNat = ballot.entries.length := by
  induction reached with
  | initial => simp at queued
  | @next before after prior event taken known =>
    by_cases old : Message.request voter request ∈ before.cluster.network
    · rcases step_waitingBallot_source taken waiting with earlier | ⟨write, rfl⟩
      · exact known old earlier
      have synced := Run.start_waitingBallot_synced taken waiting
      subst write
      have raised := prior.start_after_queued_request old taken
      rw [← (Reached.next prior _ taken).waitingBallot_at_term waiting, ← term] at raised
      exact (UInt64.lt_irrefl _ raised).elim
    cases packet_source taken queued with
    | queued earlier => exact (old earlier).elim
    | request =>
      obtain ⟨_, owner, _, _, _, _, tipTerm, tipIndex, log⟩ := Run.started_request_source taken queued old
      obtain ⟨_, _, _, entries⟩ := Run.waitingBallot_reads_disk waiting
      have tip := prior.disk_tip request.candidate
      have same : ballot.entries = (before.cluster.nodes request.candidate).entries :=
        (congrArg WaitingBallot.entries entries).trans (owner.symm ▸ log)
      have lastTerm := owner.symm ▸ tipTerm
      have lastIndex := owner.symm ▸ tipIndex
      rw [same]
      exact ⟨lastTerm.trans tip.term, (congrArg UInt64.toNat lastIndex).trans tip.index⟩

private theorem Continues.waitingBallot_before {rules : Rules} {before last : Run}
    (path : Continues rules before last) (reached : Reached rules before) {peer ballot}
    (term : ballot.term ≤ (before.cluster.nodes peer).hard.term)
    (waiting : last.waitingBallot peer = some ballot) : before.waitingBallot peer = some ballot := by
  induction path with
  | here => exact waiting
  | @next prior after earlier event taken known =>
    rcases step_waitingBallot_source taken waiting with old | ⟨write, rfl⟩
    · exact known old
    have synced := Run.start_waitingBallot_synced taken waiting
    subst write
    have afterTerm := (Reached.next (earlier.reached reached) _ taken).waitingBallot_at_term waiting
    have raised := (Run.synced_start_raises_term taken).1
    have priorTerm := UInt64.le_trans term (earlier.progress peer).term
    exact (UInt64.lt_irrefl _ (UInt64.lt_of_le_of_lt (afterTerm ▸ priorTerm) raised)).elim

private theorem Reached.request_term_le_candidate_term {rules : Rules} {run : Run} (reached : Reached rules run)
    {voter request} (queued : Message.request voter request ∈ run.cluster.network) :
    request.term ≤ (run.cluster.nodes request.candidate).hard.term := by
  rcases reached.request_has_self_vote queued with past | ⟨same, _⟩
  · exact UInt64.le_of_lt past
  · exact UInt64.le_of_eq same

/-- A remote grant compared the voter's log with the log of a candidate
still counting votes in that term. The synced self vote rules out a new
start between the request and the candidate's count. -/
theorem Reached.remote_grant_compares_waiting_log {rules : Rules} {voting voted counting : Run}
    (reached : Reached rules voting) {event grant} (cast : step rules voting event = some voted)
    (missing : grant ∉ voting.cluster.grants) (recorded : grant ∈ voted.cluster.grants)
    (remote : grant.voter ≠ grant.candidate) (later : Continues rules voted counting) {configuration campaign}
    (role : (counting.replica rules grant.candidate).role = .candidate configuration campaign)
    (term : grant.term = campaign.term) :
    LogAtLeastAsCurrent (counting.cluster.nodes grant.candidate).entries (voting.cluster.nodes grant.voter).entries := by
  obtain ⟨_, _, request, _, _, selected, owner, requestTerm, current⟩ :=
    step_remote_grant_request cast remote missing recorded
  have queued := List.mem_of_getElem? selected
  have lower := reached.request_term_le_candidate_term queued
  rw [owner, requestTerm] at lower
  have path := (Continues.next .here event cast).trans later
  have waiting := path.waitingBallot_before reached (term ▸ lower) (Run.waitingBallot_of_candidate role)
  rw [← owner] at waiting
  have ⟨tipTerm, tipIndex⟩ := reached.request_reads_waiting_log queued waiting (requestTerm.trans term)
  have disk := reached.disk_tip grant.voter
  simpa only [logIsCurrent, LogAtLeastAsCurrent, tipTerm, UInt64.le_iff_toNat_le,
    tipIndex, disk.term, disk.index, owner] using current

private theorem Continues.win_from_waiting {rules : Rules} {early last : Run}
    (path : Continues rules early last) (reached : Reached rules early) {win : Win}
    (absent : win ∉ early.wins) (won : win ∈ last.wins)
    (term : win.campaign.term ≤ (early.cluster.nodes win.campaign.candidate).hard.term) :
    ∃ counting campaign, Continues rules early counting ∧
      (counting.replica rules win.campaign.candidate).role = .candidate win.configuration campaign ∧
      campaign.term = win.campaign.term ∧ win.entries = (counting.cluster.nodes win.campaign.candidate).entries := by
  induction path with
  | here => exact (absent won).elim
  | @next before after prior event taken known =>
    by_cases old : win ∈ before.wins
    · exact known old
    have atCount := prior.reached reached
    by_cases start : ∃ peer write, event = .start peer write
    · obtain ⟨peer, write, rfl⟩ := start
      obtain ⟨rfl, _, owner, _, _, _, startedTerm⟩ := Run.started_win_source atCount.grant_ledger taken won old
      have low := UInt64.le_trans term (prior.progress win.campaign.candidate).term
      have raised := (Run.synced_start_raises_term taken).1
      rw [owner] at low
      rw [startedTerm] at raised
      exact (UInt64.lt_irrefl _ (UInt64.lt_of_le_of_lt low raised)).elim
    by_cases reply : ∃ slot, event = .reply slot
    · obtain ⟨slot, rfl⟩ := reply
      obtain ⟨reply, _, _, owner, entries, _, _, _, _, campaign, waiting, round⟩ :=
        Run.reply_win_source atCount.grant_ledger taken won old
      exact ⟨before, campaign, prior, owner.symm ▸ waiting, round, owner.symm ▸ entries⟩
    by_cases request : ∃ slot write, event = .request slot write
    · obtain ⟨slot, write, rfl⟩ := request
      exact (old ((Run.request_history taken).2 ▸ won)).elim
    have same := (step_other_history taken (fun p w h => start ⟨p, w, h⟩)
      (fun s w h => request ⟨s, w, h⟩) (fun s h => reply ⟨s, h⟩)).2
    exact (old (same ▸ won)).elim

/-- Every remote vote counted by a winner compared the winner's starting
log with the voter's disk at that grant. The grant must come before the
win, and no second start in that term can occur in between. -/
theorem Reached.remote_grant_compares_winner {rules : Rules} {voting voted last : Run}
    (reached : Reached rules voting) {event : Event} (cast : step rules voting event = some voted)
    (path : Continues rules voted last) {win : Win} (won : win ∈ last.wins) {voter : Peer}
    (counted : voter ∈ win.campaign.votes) (remote : voter ≠ win.campaign.candidate)
    (missing : (⟨voter, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ voting.cluster.grants)
    (recorded : (⟨voter, win.campaign.term, win.campaign.candidate⟩ : Grant) ∈ voted.cluster.grants) :
    LogAtLeastAsCurrent win.entries (voting.cluster.nodes voter).entries := by
  let grant : Grant := ⟨voter, win.campaign.term, win.campaign.candidate⟩
  obtain ⟨slot, write, request, rfl, _, selected, owner, round, _⟩ :=
    step_remote_grant_request cast remote missing recorded
  have absent : win ∉ voted.wins := by
    intro had
    have old := (Run.request_history cast).2 ▸ had
    exact missing ((reached.winning_quorum old).2 voter counted)

  have low := reached.request_term_le_candidate_term (List.mem_of_getElem? selected)
  rw [owner, round] at low
  have term := UInt64.le_trans low (step_progress cast win.campaign.candidate).term
  obtain ⟨_, _, wait, role, campaignTerm, entries⟩ :=
    path.win_from_waiting (Reached.next reached _ cast) absent won term
  rw [entries]
  exact reached.remote_grant_compares_waiting_log (grant := grant) cast missing recorded remote wait role campaignTerm.symm

private theorem Reached.self_grant_start {rules : Rules} {before after : Run}
    (reached : Reached rules before) {event : Event} (cast : step rules before event = some after) {peer term}
    (missing : (⟨peer, term, peer⟩ : Grant) ∉ before.cluster.grants)
    (recorded : (⟨peer, term, peer⟩ : Grant) ∈ after.cluster.grants) :
    ∃ write, event = .start peer write ∧ (after.cluster.nodes peer).hard.term = term := by
  by_cases start : ∃ starter write, event = .start starter write
  · obtain ⟨starter, write, rfl⟩ := start
    obtain ⟨owner, _, diskTerm⟩ := Run.start_grant_on_disk cast recorded missing
    change peer = starter at owner
    exact ⟨write, congrArg (fun id => Event.start id write) owner.symm, diskTerm⟩
  by_cases reply : ∃ slot, event = .reply slot
  · obtain ⟨slot, rfl⟩ := reply
    obtain ⟨_, _, rfl⟩ := Run.reply_result cast
    exact (missing recorded).elim
  by_cases request : ∃ slot write, event = .request slot write
  · obtain ⟨slot, write, rfl⟩ := request
    obtain ⟨_, delivered, rfl⟩ := Run.request_result cast
    obtain ⟨_, _, request, selected, _, owner, _⟩ := deliverVote_new_grant delivered recorded missing
    obtain ⟨_, _, _, _, started, fresh, queued⟩ := reached.request_trace (List.mem_of_getElem? selected)
    exact ((Run.started_request_source started queued fresh).2.2.1 owner.symm).elim
  exact (missing ((step_other_history cast (fun p w h => start ⟨p, w, h⟩)
    (fun s w h => request ⟨s, w, h⟩) (fun s h => reply ⟨s, h⟩)).1 ▸ recorded)).elim

private theorem Reached.self_grant_compares_winner {rules : Rules} {voting voted last : Run}
    (reached : Reached rules voting) {event : Event} (cast : step rules voting event = some voted)
    (path : Continues rules voted last) {win : Win} (won : win ∈ last.wins)
    (counted : win.campaign.candidate ∈ win.campaign.votes)
    (missing : (⟨win.campaign.candidate, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ voting.cluster.grants)
    (recorded : (⟨win.campaign.candidate, win.campaign.term, win.campaign.candidate⟩ : Grant) ∈ voted.cluster.grants) :
    win.entries = (voting.cluster.nodes win.campaign.candidate).entries := by
  obtain ⟨write, rfl, term⟩ := reached.self_grant_start cast missing recorded
  by_cases immediate : win ∈ voted.wins
  · have absent : win ∉ voting.wins := fun old => missing ((reached.winning_quorum old).2 _ counted)
    obtain ⟨_, _, _, entries, _, _, _⟩ := Run.started_win_source reached.grant_ledger cast immediate absent
    exact entries

  have saved := Reached.next reached _ cast
  obtain ⟨counting, campaign, later, role, round, entries⟩ :=
    path.win_from_waiting saved immediate won (UInt64.le_of_eq term.symm)
  have waiting := later.waitingBallot_before saved (UInt64.le_of_eq (round.trans term.symm))
    (Run.waitingBallot_of_candidate role)
  obtain ⟨_, _, _, disk⟩ := Run.waitingBallot_reads_disk waiting
  exact entries.trans ((congrArg WaitingBallot.entries disk).trans (congrArg Prod.fst (Run.start_keeps_disk_log cast _)))

/-- A counted vote compared the winner's log with the voter's disk at
that grant. A self vote uses the same log on both sides. -/
theorem Reached.grant_compares_winner {rules : Rules} {voting voted last : Run}
    (reached : Reached rules voting) {event : Event} (cast : step rules voting event = some voted)
    (path : Continues rules voted last) {win : Win} (won : win ∈ last.wins) {voter : Peer}
    (counted : voter ∈ win.campaign.votes)
    (missing : (⟨voter, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ voting.cluster.grants)
    (recorded : (⟨voter, win.campaign.term, win.campaign.candidate⟩ : Grant) ∈ voted.cluster.grants) :
    LogAtLeastAsCurrent win.entries (voting.cluster.nodes voter).entries := by
  by_cases remote : voter ≠ win.campaign.candidate
  · exact reached.remote_grant_compares_winner cast path won counted remote missing recorded
  have self := Classical.not_not.mp remote
  subst voter
  rw [reached.self_grant_compares_winner cast path won counted missing recorded]
  exact Or.inr ⟨rfl, Nat.le_refl _⟩

/-- A winner uses the voters and records from the disk where it started.
A candidate can count replies with that log or end the ballot. A new
log write after the win does not change this historical record. -/
theorem Reached.winner_start {rules : Rules} {run : Run} (reached : Reached rules run)
    {win : Win} (recorded : win ∈ run.wins) :
    ∃ before started, Reached rules before ∧ Continues rules started run ∧
      step rules before (.start win.campaign.candidate .written) = some started ∧
      win.configuration = (rules.membership (before.cluster.nodes win.campaign.candidate)).configuration ∧
      win.entries = (before.cluster.nodes win.campaign.candidate).entries ∧
      (started.cluster.nodes win.campaign.candidate).hard.term = win.campaign.term := by
  induction reached with
  | initial => simp at recorded
  | next prior event taken ih =>
    rename_i before after
    by_cases old : win ∈ before.wins
    · obtain ⟨origin, started, reachable, path, source, voters, entries, term⟩ := ih old
      exact ⟨origin, started, reachable, .next path event taken, source, voters, entries, term⟩
    by_cases start : ∃ peer write, event = .start peer write
    · obtain ⟨peer, write, rfl⟩ := start
      obtain ⟨rfl, voters, owner, entries, _, _, term⟩ := Run.started_win_source prior.grant_ledger taken recorded old
      exact ⟨before, after, prior, .here, owner ▸ taken, owner ▸ voters, owner ▸ entries, owner ▸ term⟩
    by_cases reply : ∃ slot, event = .reply slot
    · obtain ⟨slot, rfl⟩ := reply
      obtain ⟨grant, _, _, owner, entries, _, _, _, _, campaign, waiting, term⟩ :=
        Run.reply_win_source prior.grant_ledger taken recorded old
      have active := Run.waitingBallot_of_candidate waiting
      rw [term, ← entries] at active
      obtain ⟨origin, started, reachable, path, source, voters, log, durable⟩ := prior.waitingBallot_start active
      exact ⟨origin, started, reachable, .next path (.reply slot) taken, owner ▸ source, owner ▸ voters,
        owner ▸ log, owner ▸ durable⟩
    by_cases request : ∃ slot write, event = .request slot write
    · obtain ⟨slot, write, rfl⟩ := request
      have same := (Run.request_history taken).2
      exact (old (same ▸ recorded)).elim
    have same := (step_other_history taken (fun p w h => start ⟨p, w, h⟩)
      (fun s w h => request ⟨s, w, h⟩) (fun s h => reply ⟨s, h⟩)).2
    exact (old (same ▸ recorded)).elim

/-- A winner's starting configuration also traces to the prefix that
made its write possible, even if the winner later replaced its voters. -/
theorem Reached.winner_voters_from_commit {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) {win : Win} (recorded : win ∈ run.wins) :
    let node : Node := { entries := win.entries }
    win.configuration = (rules.membership node).configuration ∧
      VotersFromCommit rules run win.entries (rules.membership node) := by
  obtain ⟨before, _, prior, later, started, voters, entries, _⟩ := reached.winner_start recorded
  have path := (Continues.next .here _ started).trans later
  have origin := prior.disk_voters_from_commit (unique.of_subset path.keeps_proposals) win.campaign.candidate
  dsimp only
  rw [entries]
  exact ⟨voters, origin.carry path⟩

/-- Every entry in the starting log was written before the campaign's
term. A new term is synced before that campaign can win. -/
theorem Reached.winner_entries_before_term {rules : Rules} {run : Run} (reached : Reached rules run)
    {win : Win} (recorded : win ∈ run.wins) : ∀ entry ∈ win.entries, entry.term < win.campaign.term := by
  obtain ⟨before, _, prior, _, started, _, entries, term⟩ := reached.winner_start recorded
  intro entry member
  rw [entries] at member
  exact UInt64.lt_of_le_of_lt ((prior.disk_terms win.campaign.candidate).past entry member)
    (term ▸ (Run.synced_start_raises_term started).1)

private theorem Reached.winner_entries_trace {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) {win : Win} (won : win ∈ run.wins) :
    Traces run.cluster.proposals win.entries := by
  obtain ⟨before, _, prior, later, started, _, entries, _⟩ := reached.winner_start won
  have path := (Continues.next .here _ started).trans later
  rw [entries]
  exact ((prior.prefix_origins (unique.of_subset path.keeps_proposals)).disk win.campaign.candidate).carry
    path.keeps_proposals

/-- If a voter still has the entry, a fresh winning log must reach that
far in the same term or end in an intervening term. The write in that
term must have started with the chosen prefix. -/
theorem Reached.winner_covers_matched_write {rules : Rules} {voting last : Run}
    (reached : Reached rules last) (atVote : Reached rules voting) (unique : UniqueWrites last.cluster.proposals)
    {win : Win} (won : win ∈ last.wins) {write : Proposal} (member : write ∈ last.cluster.proposals) {voter : Peer}
    (compared : LogAtLeastAsCurrent win.entries (voting.cluster.nodes voter).entries)
    (matched : (voting.cluster.nodes voter).entries[write.prior.length]? = some write.entry)
    (writer : ∀ other ∈ last.cluster.proposals, other.entry.term = write.entry.term → other.leader = write.leader)
    (intervening : ∀ other ∈ last.cluster.proposals, write.entry.term < other.entry.term →
      other.entry.term < win.campaign.term → write.prior ++ [write.entry] <+: other.prior) :
    write.prior ++ [write.entry] <+: win.entries := by
  have floor := compared.record_floor (atVote.disk_terms voter) matched
  have nonempty : win.entries ≠ [] := by
    intro empty
    rcases floor with later | ⟨_, length⟩
    · simp [empty] at later
    · simp [empty] at length

  let tip := win.entries.getLast nonempty
  have tipTerm : tip.term = (win.entries.map Entry.term).getLastD 0 := by
    simp [tip, List.getLast?_eq_some_getLast nonempty]
  have atTip : win.entries[win.entries.length - 1]? = some tip := by
    rw [← List.getLast?_eq_getElem?, List.getLast?_eq_some_getLast nonempty]
  obtain ⟨other, written, index, entry, log⟩ := reached.winner_entries_trace unique won _ _ atTip
  have full : WrittenPrefix other <+: win.entries := by
    rw [WrittenPrefix, log]
    exact List.take_prefix _ _
  have newTerm := (congrArg Entry.term entry).trans tipTerm
  rcases floor with later | ⟨same, length⟩
  · have older := reached.winner_entries_before_term won tip (List.getLast_mem nonempty)
    have kept := intervening other written (newTerm.symm ▸ later) ((congrArg Entry.term entry).symm ▸ older)
    exact kept.trans ((List.prefix_append _ _).trans full)
  · have term := same.trans newTerm.symm
    have before : write.prior.length ≤ other.prior.length := by omega
    exact (reached.write_indexes.ordered write member other written (writer other written term.symm).symm term before).trans full

private theorem Reached.commit_writer_in_term {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (member : record ∈ run.cluster.commits) :
    ∃ win ∈ run.wins, win.campaign.candidate = record.leader ∧ win.campaign.term = record.term := by
  obtain ⟨before, _, atChoice, later, taken, choice⟩ := reached.commit_has_quorum member
  obtain ⟨win, won, leader, term, _⟩ := choice.writer_win atChoice
  exact ⟨win, ((Continues.next .here _ taken).trans later).wins_subset won, leader, term⟩

/-- A later win that lacks a commit still shares a majority side if it
has the preceding commits. On the winner's side, a configuration in an
intervening term would come from a win that already has the commit.
Changes in the commit term come from its writer. -/
theorem CommitChoice.common_side_for_later_win {rules : Rules} {before last : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (path : Continues rules before last) (unique : UniqueWrites last.cluster.proposals)
    {win : Win} (won : win ∈ last.wins) (missing : ¬ record.entries <+: win.entries)
    (writer : ∀ other ∈ last.wins, other.campaign.term = record.term → other.campaign.candidate = record.leader)
    (older : ∀ prior ∈ last.cluster.commits, prior.term < record.term → prior.entries <+: record.entries)
    (earlier : ∀ other ∈ last.wins, record.term < other.campaign.term → other.campaign.term < win.campaign.term →
      record.entries <+: other.entries)
    (preceding : ∀ prior ∈ before.cluster.commits,
      (prior.term < record.term ∨ prior.term = record.term ∧ prior.entries.length < record.entries.length) →
      prior.entries <+: win.entries) :
    ∃ side, (rules.membership { entries := record.entries }).configuration.HasSide side ∧ win.configuration.HasSide side := by
  have final := path.reached reached
  have left := choice.voters_from_commit reached (unique.of_subset path.keeps_proposals)
  obtain ⟨voters, right⟩ := final.winner_voters_from_commit unique won
  rw [voters]
  apply left.common_side (left := { entries := record.entries }) (right := { entries := win.entries }) right
  · intro write _ _ copied _ prior member drained
    have entry : write.entry ∈ record.entries := copied.subset (by simp)
    have notLater := UInt64.le_trans drained.term (choice.entries_in_term reached write.entry entry)
    apply drained.covers.trans
    apply preceding prior member
    rcases UInt64.lt_or_eq_of_le notLater with old | same
    · exact Or.inl old
    have inHistory := path.keeps_commits member
    obtain ⟨election, elected, owner, round⟩ := final.commit_writer_in_term inHistory
    have sameWriter := owner.symm.trans (writer election elected (round.trans same))
    exact Or.inr ⟨same, (choice.after_own_commit reached member sameWriter same).2⟩
  · intro write known _ copied _ prior committed drained
    have entry : write.entry ∈ win.entries := copied.subset (by simp)
    have beforeWin := final.winner_entries_before_term won write.entry entry
    obtain ⟨election, elected, owner, round, growing⟩ := final.write_has_winner known
    by_cases newer : record.term < write.entry.term
    · have covers := earlier election elected (round.symm ▸ newer) (round.symm ▸ beforeWin)
      exact (missing (covers.trans (growing.trans ((List.prefix_append _ _).trans copied)))).elim
    have byCommit : write.entry.term ≤ record.term := UInt64.le_iff_toNat_le.mpr
      (Nat.le_of_not_gt fun greater => newer (UInt64.lt_iff_toNat_lt.mpr greater))
    rcases UInt64.lt_or_eq_of_le (UInt64.le_trans drained.term byCommit) with old | same
    · exact drained.covers.trans (older prior committed old)
    have atTerm := UInt64.le_antisymm byCommit (same ▸ drained.term)
    have sameWriter := owner.symm.trans (writer election elected (round.trans atTerm))
    rcases choice.compare_own_write reached path known sameWriter atTerm with into | beyond
    · exact (List.prefix_append _ _).trans into
    · exact (missing (beyond.trans copied)).elim

/-- A shared majority side forces a later winner to have the commit.
Sends from the commit term come from its writer. Later sends keep the
prefix when their wins already have it. A send in the target term can
only use another win while the shared voter still owes its vote. -/
theorem CommitChoice.winner_covers_prefix_on_side {rules : Rules} {before last : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (path : Continues rules before last) (unique : UniqueWrites last.cluster.proposals)
    {win : Win} (won : win ∈ last.wins) (laterTerm : record.term < win.campaign.term)
    {side : List Peer} (commitSide : (rules.membership { entries := record.entries }).configuration.HasSide side)
    (electionSide : win.configuration.HasSide side)
    (writer : ∀ other ∈ last.wins, other.campaign.term = record.term → other.campaign.candidate = record.leader)
    (earlier : ∀ other ∈ last.wins, record.term < other.campaign.term → other.campaign.term < win.campaign.term →
      record.entries <+: other.entries)
    (alreadyWon : ∀ atDisk, Reached rules atDisk → Continues rules atDisk last → win ∉ atDisk.wins →
      ∀ other ∈ atDisk.wins, other.campaign.term = win.campaign.term → record.entries <+: other.entries) :
    record.entries <+: win.entries := by
  have final := path.reached reached
  obtain ⟨write, original, leader, term, chosen⟩ := choice.original_write reached
  have member := path.keeps_proposals original
  have compatible : ∀ atDisk, Reached rules atDisk → Continues rules atDisk last → ∀ append,
      append.recipient ∈ side → append.recipient ∈ win.campaign.votes →
      (⟨append.recipient, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ atDisk.cluster.grants →
      Message.append append ∈ atDisk.cluster.network → record.term ≤ append.term → append.term ≤ win.campaign.term →
      AppendFitsPrefix append record.entries := by
    intro disk atDisk toLast append _ counted missing queued lower upper
    obtain ⟨sent, other, sentReached, toDisk, elected, otherTerm, sender, log, made⟩ := atDisk.queued_append_follows_win queued
    have atQueue := toDisk.wins_subset elected
    have inHistory := toLast.wins_subset atQueue
    rcases UInt64.lt_or_eq_of_le lower with afterCommit | atCommit
    · refine ⟨_, made, Or.inl (List.IsPrefix.trans (?_ : record.entries <+: other.entries) log)⟩
      rcases UInt64.lt_or_eq_of_le upper with beforeWin | sameTerm
      · exact earlier other inHistory (otherTerm.symm ▸ afterCommit) (otherTerm.symm ▸ beforeWin)
      · have unavailable : win ∉ disk.wins := fun w => missing ((atDisk.winning_quorum w).2 _ counted)
        exact alreadyWon disk atDisk toLast unavailable other atQueue (otherTerm.trans sameTerm)
    · have owner : append.sender = write.leader := sender.symm.trans ((writer other inHistory (otherTerm.trans atCommit.symm)).trans leader.symm)
      obtain ⟨source, _, _, request, comparable⟩ :=
        atDisk.queued_append_compares_writer_prefix_along toLast queued member owner (atCommit.symm.trans term.symm)
      exact ⟨source.cluster.nodes append.sender, request, chosen ▸ comparable⟩

  have diskSide := choice.voters_in_prefix reached ▸ commitSide
  obtain ⟨voter, _, counted, voting, voted, event, atVote, cast, later, missing, granted, copied, _⟩ :=
    choice.shared_voter_keeps_prefix reached (unique.of_subset path.keeps_proposals) path won laterTerm
      diskSide electionSide compatible
  have compared := atVote.grant_compares_winner cast later won counted missing granted
  have matched : (voting.cluster.nodes voter).entries[write.prior.length]? = some write.entry := by
    obtain ⟨suffix, full⟩ := copied
    rw [← full, ← chosen, List.getElem?_append_left (by simp)]
    simp
  have oneWriter : ∀ other ∈ last.cluster.proposals, other.entry.term = write.entry.term → other.leader = write.leader := by
    intro other known same
    obtain ⟨election, saved, owner, electionTerm, _⟩ := final.write_has_winner known
    exact owner.symm.trans ((writer election saved (electionTerm.trans (same.trans term))).trans leader.symm)
  have intervening : ∀ other ∈ last.cluster.proposals, write.entry.term < other.entry.term →
      other.entry.term < win.campaign.term → write.prior ++ [write.entry] <+: other.prior := by
    intro other known afterCommit beforeWin
    obtain ⟨election, saved, _, electionTerm, grows⟩ := final.write_has_winner known
    have includes := earlier election saved (electionTerm.symm ▸ term ▸ afterCommit) (electionTerm.symm ▸ beforeWin)
    exact chosen.symm ▸ includes.trans grows
  exact chosen ▸ final.winner_covers_matched_write atVote unique won member compared matched oneWriter intervening

private theorem oldest_win_matching {wins : List Win} {test : Win → Prop} (existsWin : ∃ win ∈ wins, test win) :
    ∃ win ∈ wins, test win ∧ ∀ prior, prior <:+ wins → win ∉ prior → ∀ other ∈ prior, ¬test other := by
  induction wins with
  | nil => simp at existsWin
  | cons latest older ih =>
    by_cases earlier : ∃ win ∈ older, test win
    · obtain ⟨win, member, matched, first⟩ := ih earlier
      refine ⟨win, List.mem_cons_of_mem _ member, matched, ?_⟩
      intro prior suffix missing other stored
      rcases List.suffix_cons_iff.mp suffix with rfl | previous
      · exact (missing (List.mem_cons_of_mem _ member)).elim
      · exact first prior previous missing other stored
    · obtain ⟨win, member, matched⟩ := existsWin
      rcases List.mem_cons.mp member with rfl | olderWin
      · refine ⟨win, by simp, matched, ?_⟩
        intro prior suffix missing other stored found
        rcases List.suffix_cons_iff.mp suffix with rfl | previous
        · exact missing (by simp)
        · exact earlier ⟨other, previous.subset stored, found⟩
      · exact (earlier ⟨win, olderWin, matched⟩).elim

/-- Choose the oldest win in the target term that lacks the commit.
Every win already recorded when its shared voter grants has the prefix
if it came from the target term. The commit can be recorded after the
oldest such win. The shared voter still wrote the prefix before voting. -/
theorem CommitChoice.term_covers_prefix_on_sides {rules : Rules} {before last : Run} {record : CommitRecord}
    (choice : CommitChoice rules before record) (reached : Reached rules before)
    (path : Continues rules before last) (unique : UniqueWrites last.cluster.proposals)
    {term : UInt64} (laterTerm : record.term < term)
    (writer : ∀ other ∈ last.wins, other.campaign.term = record.term → other.campaign.candidate = record.leader)
    (earlier : ∀ other ∈ last.wins, record.term < other.campaign.term → other.campaign.term < term →
      record.entries <+: other.entries)
    (shared : ∀ other ∈ last.wins, other.campaign.term = term → ¬ record.entries <+: other.entries →
      ∃ side, (rules.membership { entries := record.entries }).configuration.HasSide side ∧ other.configuration.HasSide side) :
    ∀ win ∈ last.wins, win.campaign.term = term → record.entries <+: win.entries := by
  intro win won round
  by_cases covered : record.entries <+: win.entries
  · exact covered
  obtain ⟨first, recorded, ⟨atTerm, missing⟩, oldest⟩ := oldest_win_matching
    (test := fun w => w.campaign.term = term ∧ ¬ record.entries <+: w.entries) ⟨win, won, round, covered⟩
  obtain ⟨side, commitSide, electionSide⟩ := shared first recorded atTerm missing
  have prior : ∀ current ∈ last.wins, record.term < current.campaign.term →
      current.campaign.term < first.campaign.term → record.entries <+: current.entries := by
    simpa only [atTerm] using earlier
  have contains := choice.winner_covers_prefix_on_side reached path unique recorded (atTerm ▸ laterTerm)
    commitSide electionSide writer prior (fun atDisk _ history absent other member same => by
      by_cases has : record.entries <+: other.entries
      · exact has
      · exact (oldest atDisk.wins history.wins_suffix absent other member ⟨same.trans atTerm, has⟩).elim)
  exact (missing contains).elim

/-- Two winners in one term must name the same candidate if their logs
start with the same prefix covering the commits from earlier terms. -/
theorem Reached.same_candidate_after_shared_commits {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) {a b : Win} (first : a ∈ run.wins) (second : b ∈ run.wins)
    (term : a.campaign.term = b.campaign.term) {cut : List Entry} (sharedA : cut <+: a.entries) (sharedB : cut <+: b.entries)
    (covers : ∀ record ∈ run.cluster.commits, record.term < a.campaign.term → record.entries <+: cut) :
    a.campaign.candidate = b.campaign.candidate := by
  obtain ⟨votersA, fromA⟩ := reached.winner_voters_from_commit unique first
  obtain ⟨votersB, fromB⟩ := reached.winner_voters_from_commit unique second
  apply reached.same_candidate_on_side first second
    (voters := (rules.membership { entries := cut }).configuration.transitionSide) _ _ term
  · rw [votersA]
    exact fromA.has_side_after (node := { entries := a.entries }) sharedA
      (fun entry member record committed older =>
        covers record committed (UInt64.lt_of_le_of_lt older (reached.winner_entries_before_term first entry member)))
  · rw [votersB]
    exact fromB.has_side_after (node := { entries := b.entries }) sharedB
      (fun entry member record committed older =>
        covers record committed (term.symm ▸ UInt64.lt_of_le_of_lt older (reached.winner_entries_before_term second entry member)))

/-- Two winners in one term agree once each has the earlier commits.
Their logs can end at different indices or contain different suffixes. -/
theorem Reached.same_candidate_with_earlier_commits {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) {a b : Win} (first : a ∈ run.wins) (second : b ∈ run.wins)
    (term : a.campaign.term = b.campaign.term)
    (coversA : ∀ record ∈ run.cluster.commits, record.term < a.campaign.term → record.entries <+: a.entries)
    (coversB : ∀ record ∈ run.cluster.commits, record.term < b.campaign.term → record.entries <+: b.entries) :
    a.campaign.candidate = b.campaign.candidate := by
  obtain ⟨_, left, right, maximal⟩ := exists_longest_common_prefix a.entries b.entries
  exact reached.same_candidate_after_shared_commits unique first second term left right
    (fun record committed older => maximal _ (coversA record committed older) (coversB record committed (term ▸ older)))

private theorem exists_minimal_key {α : Type} (key : α → Nat) (test : α → Prop) (witness : ∃ x, test x) :
    ∃ x, test x ∧ ∀ y, key y < key x → ¬test y := by
  obtain ⟨first, found⟩ := witness
  suffices minimize : ∀ n, (∃ x, key x = n ∧ test x) → ∃ x, test x ∧ ∀ y, key y < key x → ¬test y from
    minimize (key first) ⟨first, rfl, found⟩
  intro n
  induction n using Nat.strongRecOn with
  | ind n smaller =>
    rintro ⟨x, indexed, yes⟩
    by_cases prior : ∃ y, key y < n ∧ test y
    · obtain ⟨y, less, holds⟩ := prior
      exact smaller (key y) less ⟨y, rfl, holds⟩
    · exact ⟨x, yes, fun y less holds => prior ⟨y, indexed ▸ less, holds⟩⟩

private def WinCoversEarlier (run : Run) (n : Nat) : Prop :=
  ∀ win ∈ run.wins, win.campaign.term.toNat = n →
    ∀ record ∈ run.cluster.commits, record.term < win.campaign.term → record.entries <+: win.entries

private def WinnersAgree (run : Run) (n : Nat) : Prop :=
  ∀ a ∈ run.wins, ∀ b ∈ run.wins, a.campaign.term.toNat = n → b.campaign.term.toNat = n →
    a.campaign.candidate = b.campaign.candidate

private theorem Reached.term_safety {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) (n : Nat) : WinCoversEarlier run n ∧ WinnersAgree run n := by
  induction n using Nat.strongRecOn with
  | ind n older =>
    have complete : WinCoversEarlier run n := by
      intro target elected round record committed beforeWin
      apply Classical.byContradiction
      intro missing
      let bad (prior : CommitRecord) : Prop := prior ∈ run.cluster.commits ∧ prior.term < target.campaign.term ∧
        ∃ win ∈ run.wins, win.campaign.term.toNat = n ∧ ¬ prior.entries <+: win.entries
      obtain ⟨leastTerm, badAtTerm, firstTerm⟩ := exists_minimal_key (fun p : CommitRecord => p.term.toNat) bad
        ⟨record, committed, beforeWin, target, elected, round, missing⟩
      obtain ⟨least, ⟨⟨stored, earlierWin, win, won, atRound, absent⟩, term⟩, firstIndex⟩ :=
        exists_minimal_key (fun p : CommitRecord => p.entries.length) (fun p => bad p ∧ p.term = leastTerm.term)
          ⟨leastTerm, badAtTerm, rfl⟩
      have low : least.term.toNat < n := round ▸ UInt64.lt_iff_toNat_lt.mp earlierWin
      obtain ⟨before, _, prior, later, taken, choice⟩ := reached.commit_has_quorum stored
      have path := (Continues.next .here _ taken).trans later
      obtain ⟨leader, winning, owner, ballotTerm, initial⟩ := choice.writer_win prior
      have wonEarlier := path.wins_subset winning

      have writer : ∀ other ∈ run.wins, other.campaign.term = least.term → other.campaign.candidate = least.leader := by
        intro other member same
        exact ((older least.term.toNat low).2 other member leader wonEarlier
          (congrArg UInt64.toNat same) (congrArg UInt64.toNat ballotTerm)).trans owner
      have already : ∀ p ∈ run.cluster.commits, p.term < least.term → p.entries <+: least.entries := by
        intro p member beforeLeast
        exact ((older least.term.toNat low).1 leader wonEarlier (congrArg UInt64.toNat ballotTerm) p member
          (ballotTerm.symm ▸ beforeLeast)).trans initial
      have carried : ∀ other ∈ run.wins, least.term < other.campaign.term → other.campaign.term < target.campaign.term →
          least.entries <+: other.entries := by
        intro other member afterLeast beforeTarget
        have lower : other.campaign.term.toNat < n := round ▸ UInt64.lt_iff_toNat_lt.mp beforeTarget
        exact (older other.campaign.term.toNat lower).1 other member rfl least stored afterLeast

      have completeTerm := choice.term_covers_prefix_on_sides prior path unique earlierWin writer carried
        (fun other member same missing => by
          apply choice.common_side_for_later_win prior path unique member missing writer already
          · intro intermediate known afterLeast beforeOther
            exact carried intermediate known afterLeast (same ▸ beforeOther)
          · intro p recorded ordering
            apply Classical.byContradiction
            intro notCovered
            have beforeOther : p.term < target.campaign.term := by
              rcases ordering with low | ⟨equal, _⟩
              · exact UInt64.lt_trans low earlierWin
              · exact equal.symm ▸ earlierWin
            have failure : bad p := ⟨path.keeps_commits recorded, beforeOther, other, member, round ▸ congrArg UInt64.toNat same,
              notCovered⟩
            rcases ordering with priorTerm | ⟨equal, short⟩
            · exact firstTerm p (term ▸ UInt64.lt_iff_toNat_lt.mp priorTerm) failure
            · exact firstIndex p short ⟨failure, equal.trans term⟩)
      exact absent (completeTerm win won (UInt64.toNat_inj.mp (atRound.trans round.symm)))

    refine ⟨complete, ?_⟩
    intro a first b second termA termB
    exact reached.same_candidate_with_earlier_commits unique first second (UInt64.toNat_inj.mp (termA.trans termB.symm))
      (complete a first termA) (complete b second termB)

structure SafeHistory (run : Run) : Prop where
  unique_writes : UniqueWrites run.cluster.proposals
  leader_complete : ∀ win ∈ run.wins, ∀ record ∈ run.cluster.commits,
    record.term < win.campaign.term → record.entries <+: win.entries
  election_agrees : ∀ a ∈ run.wins, ∀ b ∈ run.wins, a.campaign.term = b.campaign.term →
    a.campaign.candidate = b.campaign.candidate

private theorem Reached.safety_of_unique_writes {rules : Rules} {run : Run} (reached : Reached rules run)
    (unique : UniqueWrites run.cluster.proposals) : SafeHistory run where
  unique_writes := unique
  leader_complete win won := (reached.term_safety unique win.campaign.term.toNat).1 win won rfl
  election_agrees a wonA b wonB same := (reached.term_safety unique a.campaign.term.toNat).2 a wonA b wonB rfl
    (congrArg UInt64.toNat same.symm)

/-- The history adds a write only after its writer won. Use election
agreement just before that write to preserve uniqueness. Then use the
term argument on the new history, including any new wins and commits. -/
theorem Reached.safe_history {rules : Rules} {run : Run} (reached : Reached rules run) : SafeHistory run := by
  induction reached with
  | initial => exact ⟨by simp [UniqueWrites], by simp, by simp⟩
  | @next before after prior event taken known =>
    have reached := Reached.next prior event taken
    apply reached.safety_of_unique_writes
    rcases (step_writes taken).proposals with unchanged | ⟨write, written⟩
    · exact unchanged ▸ known.unique_writes
    obtain ⟨voters, ballot, elected, leading⟩ := written.leader
    obtain ⟨active, membership⟩ := Run.leader_ballot_on_disk leading
    obtain ⟨win, won, _, sameBallot, _⟩ := prior.live_winner write.leader active (membership.symm ▸ elected)
    have candidate := (prior.grant_ledger.campaigns write.leader ballot active).1
    have round := (prior.ballots_at_term write.leader ballot active).trans written.term.symm
    have owner : ∀ other ∈ before.cluster.proposals, write.entry.term = other.entry.term → write.leader = other.leader := by
      intro other member term
      obtain ⟨earlier, recorded, earlierOwner, earlierTerm, _⟩ := prior.write_has_winner member
      have sameTerm := sameBallot ▸ round.trans (term.trans earlierTerm.symm)
      have writer : win.campaign.candidate = write.leader := sameBallot ▸ candidate
      exact writer.symm.trans ((known.election_agrees win won earlier recorded sameTerm).trans earlierOwner)

    intro a first b second term index
    rcases List.mem_cons.mp (written.added ▸ first) with equal | oldA <;>
      rcases List.mem_cons.mp (written.added ▸ second) with other | oldB
    · exact equal.trans other.symm
    · subst a
      exact reached.writes_same_writer_term_index first second (owner b oldB term) term index
    · subst b
      exact reached.writes_same_writer_term_index first second (owner a oldA term.symm).symm term index
    · exact known.unique_writes a oldA b oldB term index

private theorem Reached.commit_prefix_in_newer_term {rules : Rules} {run : Run} (reached : Reached rules run)
    {a b : CommitRecord} (first : a ∈ run.cluster.commits) (second : b ∈ run.cluster.commits)
    (older : a.term < b.term) : a.entries <+: b.entries := by
  obtain ⟨_, _, atChoice, later, taken, choice⟩ := reached.commit_has_quorum second
  obtain ⟨win, won, _, term, starts⟩ := choice.writer_win atChoice
  have elected := ((Continues.next .here _ taken).trans later).wins_subset won
  exact (reached.safe_history.leader_complete win elected a first (term.symm ▸ older)).trans starts

/-- The chosen prefixes agree through the shorter one. A newer writer
starts with the earlier commit. Commits in one term use one writer. -/
theorem Reached.commit_prefixes_compare {rules : Rules} {run : Run} (reached : Reached rules run)
    {a b : CommitRecord} (first : a ∈ run.cluster.commits) (second : b ∈ run.cluster.commits) :
    a.entries <+: b.entries ∨ b.entries <+: a.entries := by
  by_cases inOrder : a.term ≤ b.term
  · rcases UInt64.lt_or_eq_of_le inOrder with older | same
    · exact Or.inl (reached.commit_prefix_in_newer_term first second older)
    obtain ⟨electionA, wonA, ownerA, roundA⟩ := reached.commit_writer_in_term first
    obtain ⟨electionB, wonB, ownerB, roundB⟩ := reached.commit_writer_in_term second
    have leader := reached.safe_history.election_agrees electionA wonA electionB wonB
      (roundA.trans (same.trans roundB.symm))
    have writer : a.leader = b.leader := ownerA.symm.trans (leader.trans ownerB)

    obtain ⟨_, _, atA, laterA, tookA, chooseA⟩ := reached.commit_has_quorum first
    obtain ⟨_, _, atB, laterB, tookB, chooseB⟩ := reached.commit_has_quorum second
    obtain ⟨write, member, owner, term, chosen⟩ := chooseA.original_write atA
    have recorded := ((Continues.next .here _ tookA).trans laterA).keeps_proposals member
    exact chosen ▸ chooseB.compare_own_write atB ((Continues.next .here _ tookB).trans laterB)
      recorded (owner.trans writer) (term.trans same)
  · have older : b.term < a.term := UInt64.lt_iff_toNat_lt.mpr
      (Nat.lt_of_not_ge fun order => inOrder (UInt64.le_iff_toNat_le.mpr order))
    exact Or.inr (reached.commit_prefix_in_newer_term second first older)

private theorem Reached.read_floor_through_term {rules : Rules} {run : Run} (reached : Reached rules run)
    (leader : Peer) {campaign : Campaign} (active : (run.cluster.nodes leader).campaign = some campaign)
    (electedHere : elected (run.startingVoters leader) campaign = true)
    (ready : ∃ record ∈ run.cluster.commits, record.term = campaign.term)
    {prior : CommitRecord} (recorded : prior ∈ run.cluster.commits) (through : prior.term ≤ campaign.term) :
    prior.entries.length ≤ (run.cluster.nodes leader).committed := by
  obtain ⟨reader, reading, _, ballot, _⟩ := reached.live_winner leader active electedHere
  have diskTerm := reached.ballots_at_term leader campaign active
  have owns := (reached.grant_ledger.campaigns leader campaign active).1
  have inTerm {record : CommitRecord} (chosen : record ∈ run.cluster.commits) (term : record.term = campaign.term) :
      record.entries.length ≤ (run.cluster.nodes leader).committed := by
    obtain ⟨writer, wrote, source, round⟩ := reached.commit_writer_in_term chosen
    have same := reached.safe_history.election_agrees writer wrote reader reading (round.trans (term.trans
      (congrArg Campaign.term ballot).symm))
    have sameLeader : record.leader = leader := source.symm.trans (same.trans ((congrArg Campaign.candidate ballot).trans owns))
    have prefixAtReader := reached.own_commit_in_live_campaign chosen (sameLeader.symm ▸ active)
      (sameLeader.symm ▸ (diskTerm.symm.trans term.symm))
    have fits := prefixAtReader.length_le
    rw [sameLeader, List.length_take] at fits
    exact Nat.le_trans fits (Nat.min_le_left _ _)

  rcases UInt64.lt_or_eq_of_le through with older | same
  · obtain ⟨current, chosen, term⟩ := ready
    exact Nat.le_trans (reached.commit_prefix_in_newer_term recorded chosen (term.symm ▸ older)).length_le (inTerm chosen term)
  · exact inTerm recorded same

/-- A live leader that has committed in its term knows every commit
recorded so far if no higher term has elected a leader. A fresh read
round still needs to rule out such a win. -/
theorem Reached.read_floor_without_higher_win {rules : Rules} {run : Run} (reached : Reached rules run)
    (leader : Peer) {campaign : Campaign} (active : (run.cluster.nodes leader).campaign = some campaign)
    (electedHere : elected (run.startingVoters leader) campaign = true)
    (ready : ∃ record ∈ run.cluster.commits, record.term = campaign.term)
    (noHigher : ∀ win ∈ run.wins, win.campaign.term ≤ campaign.term)
    {prior : CommitRecord} (recorded : prior ∈ run.cluster.commits) :
    prior.entries.length ≤ (run.cluster.nodes leader).committed := by
  obtain ⟨writer, wrote, _, term⟩ := reached.commit_writer_in_term recorded
  exact reached.read_floor_through_term leader active electedHere ready recorded (term ▸ noHigher writer wrote)

private theorem take_eq_of_common_prefix {entries a b : List Entry} {through : Nat}
    (fits : through ≤ entries.length) (left : entries <+: a) (right : entries <+: b) : a.take through = b.take through := by
  have cut {log : List Entry} (has : entries <+: log) : entries.take through = log.take through := by
    rw [List.prefix_iff_eq_take.mp has, List.take_take, Nat.min_eq_left fits]
  exact (cut left).symm.trans (cut right)

/-- Two replicas that learned a commit through an index have the same
prefix through that index. The replicas can have learned it in different
terms and from different current voter sets. -/
theorem Reached.disk_commits_agree {rules : Rules} {run : Run} (reached : Reached rules run)
    (a b : Peer) (through : Nat) (left : through ≤ (run.cluster.nodes a).committed)
    (right : through ≤ (run.cluster.nodes b).committed) :
    (run.cluster.nodes a).entries.take through = (run.cluster.nodes b).entries.take through := by
  by_cases empty : through = 0
  · simp [empty]
  have positive := Nat.pos_of_ne_zero empty
  have unique := reached.safe_history.unique_writes
  obtain ⟨x, first, xFits, copiedA⟩ := reached.node_commit_has_prefix unique a (Nat.lt_of_lt_of_le positive left)
  obtain ⟨y, second, yFits, copiedB⟩ := reached.node_commit_has_prefix unique b (Nat.lt_of_lt_of_le positive right)

  have atA := (List.take_prefix_take_left left).trans copiedA
  have atB := (List.take_prefix_take_left right).trans copiedB
  rcases reached.commit_prefixes_compare first second with intoB | intoA
  · have shared := take_eq_of_common_prefix (Nat.le_trans left xFits) (List.prefix_refl _) intoB
    exact take_eq_of_common_prefix (by simp [List.length_take_of_le (Nat.le_trans left xFits)]) atA (shared.symm ▸ atB)
  · have shared := take_eq_of_common_prefix (Nat.le_trans right yFits) intoA (List.prefix_refl _)
    exact take_eq_of_common_prefix (by simp [List.length_take_of_le (Nat.le_trans right yFits)]) (shared ▸ atA) atB

/-- A committed entry comes from a write on the writer's disk when the
quorum chose it. The proposal stays in the history after a restart. -/
theorem Reached.commit_entry_origin {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) {offset : Nat} {entry : Entry}
    (present : record.entries[offset]? = some entry) : Issued run.cluster.proposals offset entry := by
  obtain ⟨before, _, source, later, taken, choice⟩ := reached.commit_has_quorum recorded
  have path : Continues rules before run := (Continues.next .here _ taken).trans later
  have inside := (List.getElem?_eq_some_iff.mp present).1
  rw [choice.chosen, List.length_take] at inside
  rw [choice.chosen, List.getElem?_take_of_lt (Nat.lt_min.mp inside).1] at present
  obtain ⟨write, member, index, same⟩ := source.disk_entry_origin present
  exact ⟨write, path.keeps_proposals member, index, same⟩

/-- A new proposal cannot commit at an index that was committed when
its caller invoked the write. Compare the two commits and find the
original write at that index. -/
theorem Continues.new_proposal_after_invocation {rules : Rules} {invocation response : Run}
    (later : Continues rules invocation response) (atInvocation : Reached rules invocation)
    {write : Proposal} (fresh : write ∉ invocation.cluster.proposals) (wrote : write ∈ response.cluster.proposals)
    {record : CommitRecord} (recorded : record ∈ response.cluster.commits)
    (committed : record.entries[write.prior.length]? = some write.entry)
    {prior : CommitRecord} (earlier : prior ∈ invocation.cluster.commits) :
    prior.entries.length ≤ write.prior.length := by
  apply Nat.le_of_not_gt
  intro before
  have reached := later.reached atInvocation
  have earlierEntry : prior.entries[write.prior.length]? = some write.entry := by
    rcases reached.commit_prefixes_compare (later.keeps_commits earlier) recorded with intoRecord | intoPrior
    · rw [List.getElem?_eq_getElem before]
      exact (List.prefix_iff_getElem?.mp intoRecord _ before).symm.trans committed
    · have inside := (List.getElem?_eq_some_iff.mp committed).1
      rw [List.getElem?_eq_getElem inside] at committed
      exact (List.prefix_iff_getElem?.mp intoPrior _ inside).trans committed
  obtain ⟨original, member, slot, entry⟩ := atInvocation.commit_entry_origin earlier earlierEntry
  have same := reached.safe_history.unique_writes original (later.keeps_proposals member) write wrote
    (congrArg Entry.term entry) slot
  exact fresh (same ▸ member)

/-- A commit can name a prefix after the writer's disk no longer has
it. Compare the disk at the commit step with the receiver's disk now. -/
theorem Reached.commit_matches_disk {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) (peer : Peer) :
    TermPrefixesAgree record.entries (run.cluster.nodes peer).entries := by
  obtain ⟨before, _, source, later, committed, choice⟩ := reached.commit_has_quorum recorded
  have path : Continues rules before run := (Continues.next .here _ committed).trans later
  have unique := reached.safe_history.unique_writes
  have origin := (source.prefix_origins (unique.of_subset path.keeps_proposals)).disk record.leader
  have traced := traces_of_prefix origin (choice.chosen.symm ▸ List.take_prefix record.index _)
  exact Traces.agree unique (traced.carry path.keeps_proposals) ((reached.prefix_origins unique).disk peer)

/-- If the receiver has learned commit through an index, it agrees with
any recorded commit that reaches the same index. -/
theorem Reached.known_commit_matches_record {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) (peer : Peer) {index : Nat}
    (known : index ≤ (run.cluster.nodes peer).committed) (covered : index ≤ record.entries.length) :
    (run.cluster.nodes peer).entries.take index = record.entries.take index := by
  by_cases empty : index = 0
  · simp [empty]
  have positive := Nat.pos_of_ne_zero empty
  obtain ⟨source, chosen, fits, copied⟩ := reached.node_commit_has_prefix reached.safe_history.unique_writes peer
    (Nat.lt_of_lt_of_le positive known)
  have disk := take_eq_of_common_prefix (through := index) (by simpa only [List.length_take_of_le fits] using known)
    copied (List.take_prefix _ _)
  rcases reached.commit_prefixes_compare chosen recorded with intoRecord | intoSource
  · exact disk.trans (take_eq_of_common_prefix (Nat.le_trans known fits) (List.prefix_refl _) intoRecord)
  · exact disk.trans (take_eq_of_common_prefix covered intoSource (List.prefix_refl _))

/-- The lowest higher win shares a majority side with the reader.
The winner starts with the commits that drained the reader's voter
writes. Its own voter writes come from terms no higher than the
reader's, so their drained commits are on the reader's disk. -/
theorem Reached.lowest_higher_win_shares_side {rules : Rules} {run : Run} (reached : Reached rules run)
    (leader : Peer) {campaign : Campaign} (active : (run.cluster.nodes leader).campaign = some campaign)
    (electedHere : elected (run.startingVoters leader) campaign = true)
    (ready : ∃ record ∈ run.cluster.commits, record.term = campaign.term)
    {win : Win} (won : win ∈ run.wins) (higher : campaign.term < win.campaign.term)
    (least : ∀ other ∈ run.wins, campaign.term < other.campaign.term → win.campaign.term ≤ other.campaign.term) :
    ∃ side, (rules.membership (run.cluster.nodes leader)).configuration.HasSide side ∧ win.configuration.HasSide side := by
  have safe := reached.safe_history
  obtain ⟨voters, origin⟩ := reached.winner_voters_from_commit safe.unique_writes won
  rw [voters]
  apply (reached.disk_voters_from_commit safe.unique_writes leader).common_side origin
  · intro write _ _ copied _ record committed drained
    have onReader : write.entry ∈ (run.cluster.nodes leader).entries := copied.subset (by simp)
    have written := (reached.ballots_at_term leader campaign active).symm ▸ (reached.disk_terms leader).past write.entry onReader
    exact drained.covers.trans (safe.leader_complete win won record committed
      (UInt64.lt_of_le_of_lt (UInt64.le_trans drained.term written) higher))
  · intro write original _ copied _ record committed drained
    have onWinner : write.entry ∈ win.entries := copied.subset (by simp)
    have below := reached.winner_entries_before_term won write.entry onWinner
    obtain ⟨writer, saved, _, term, _⟩ := reached.write_has_winner original
    have written : write.entry.term ≤ campaign.term := UInt64.not_lt.mp fun newer =>
      UInt64.not_le.mpr below (term ▸ least writer saved (term.symm ▸ newer))
    have known := reached.read_floor_through_term leader active electedHere ready committed (UInt64.le_trans drained.term written)
    have same := reached.known_commit_matches_record committed leader known (Nat.le_refl _)
    exact drained.covers.trans (List.prefix_iff_eq_take.mpr (by simpa using same.symm))

private theorem least_higher_win {wins : List Win} {term : UInt64}
    (existsWin : ∃ win ∈ wins, term < win.campaign.term) :
    ∃ win ∈ wins, term < win.campaign.term ∧
      ∀ other ∈ wins, term < other.campaign.term → win.campaign.term ≤ other.campaign.term := by
  induction wins with
  | nil => simp at existsWin
  | cons head tail ih =>
    by_cases below : ∃ win ∈ tail, term < win.campaign.term
    · obtain ⟨least, found, higher, lower⟩ := ih below
      by_cases first : term < head.campaign.term
      · rcases UInt64.le_total head.campaign.term least.campaign.term with headLeast | tailLeast
        · refine ⟨head, by simp, first, ?_⟩
          intro other member above
          rcases List.mem_cons.mp member with rfl | later
          · exact UInt64.le_refl _
          · exact UInt64.le_trans headLeast (lower other later above)
        · refine ⟨least, List.mem_cons_of_mem _ found, higher, ?_⟩
          intro other member above
          rcases List.mem_cons.mp member with rfl | later
          · exact tailLeast
          · exact lower other later above
      · refine ⟨least, List.mem_cons_of_mem _ found, higher, ?_⟩
        intro other member above
        rcases List.mem_cons.mp member with rfl | later
        · exact (first above).elim
        · exact lower other later above
    · obtain ⟨win, member, higher⟩ := existsWin
      rcases List.mem_cons.mp member with rfl | later
      · refine ⟨win, by simp, higher, ?_⟩
        intro other member above
        rcases List.mem_cons.mp member with rfl | later
        · exact UInt64.le_refl _
        · exact (below ⟨other, later, above⟩).elim
      · exact (below ⟨win, later, higher⟩).elim

/-- If each peer in a read quorum has the reader's term on disk at or
since invocation, there was no higher win at invocation. The first
higher term would have a voter in both quorums. Its durable vote rules
out the lower term at that voter for the rest of the history. -/
theorem Reached.read_contacts_exclude_higher_win {rules : Rules} {run : Run} (reached : Reached rules run)
    (leader : Peer) {campaign : Campaign} (active : (run.cluster.nodes leader).campaign = some campaign)
    (electedHere : elected (run.startingVoters leader) campaign = true)
    (ready : ∃ record ∈ run.cluster.commits, record.term = campaign.term)
    (contacts : Peer → Bool) (quorum : hasQuorum (rules.membership (run.cluster.nodes leader)).configuration contacts = true)
    (fresh : ∀ voter, contacts voter = true → ∃ written, Continues rules run written ∧
      (written.cluster.nodes voter).hard.term = campaign.term) :
    ∀ win ∈ run.wins, win.campaign.term ≤ campaign.term := by
  intro win won
  apply UInt64.not_lt.mp
  intro higher
  obtain ⟨first, recorded, laterTerm, least⟩ := least_higher_win ⟨win, won, higher⟩
  obtain ⟨side, readerSide, winSide⟩ := reached.lowest_higher_win_shares_side leader active electedHere ready recorded laterTerm least
  obtain ⟨election, grants⟩ := reached.winning_quorum recorded
  obtain ⟨voter, _, heard, voted⟩ := quorums_intersect_on _ _ side _ _ readerSide winSide quorum election
  obtain ⟨written, later, term⟩ := fresh voter heard
  have held := reached.grant_ledger.durable _ (grants voter (List.contains_iff_mem.mp voted))
  have onDisk : first.campaign.term ≤ (run.cluster.nodes voter).hard.term := by
    rcases held with earlier | ⟨same, _⟩
    · exact UInt64.le_of_lt earlier
    · exact same ▸ UInt64.le_refl _
  exact UInt64.not_le.mpr laterTerm (term ▸ UInt64.le_trans onDisk (later.progress voter).term)

end QuorumKit.ClusterHistory.Changing
