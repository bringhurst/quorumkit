import QuorumKit.Raft.History.Log.TermOrder
import QuorumKit.Raft.History.Log.Provenance
import QuorumKit.Raft.History.Replication.CommitPrefix
import QuorumKit.Raft.History.Persistence.AppendStorage
import QuorumKit.Raft.History.Membership.MembershipWrite
import QuorumKit.Raft.History.Election.VoteFlights

/-!
# Starting a ballot and counting votes

Each candidate reads its voters from disk. Follow the write of its self
vote through `Run.start`, then deliver requests and replies with
`Run.request` and `Run.reply`.
-/

namespace QuorumKit.Raft.History.Changing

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
  -- Which votes can this peer count? The ballot belongs to the list it used when it started
  -- the campaign.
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

theorem Run.saveBallot_wins_suffix (run : Run) (peer : Peer) (node : Node) (replica : ReplicaState) :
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

    -- A candidate can ask other voters only after saving its own vote. Look at the requests
    -- and the grants separately.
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

  -- Check both names against the receiver's list. The sender and receiver can have
  -- different configuration entries.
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

    -- Take a grant made before the reply. If its term is still current, we must still find
    -- the same choice on disk.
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

end QuorumKit.Raft.History.Changing
