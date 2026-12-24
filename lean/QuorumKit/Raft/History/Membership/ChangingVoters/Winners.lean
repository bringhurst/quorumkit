import QuorumKit.Raft.History.Membership.ChangingVoters.Commit

/-!
# The voters and log that a winner started with

A reply can arrive after the voter has changed its log. Trace each grant
back to the two log tips the voter compared.
-/

namespace QuorumKit.Raft.History.Changing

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

  -- Only the candidate named in the grant gets to count it. Every other peer keeps its
  -- campaign.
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

      -- A queued request predates this new campaign. Compare terms to rule out reusing its
      -- ballot.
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

  -- Recover the voters from the disk at the start of the winning campaign. Later writes may
  -- already have changed the list.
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

end QuorumKit.Raft.History.Changing
