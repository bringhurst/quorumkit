import QuorumKit.Raft.History.Membership.ChangingVoters.Votes

/-!
# Follow a live ballot from election through append replies
-/

namespace QuorumKit.Raft.History.Changing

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
    -- Writing a new voter list preserves the term. A live ballot still belongs to the same
    -- election.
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

theorem step_progress {rules : Rules} {before after : Run} {event : Event}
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

theorem step_nonballot_keeps_campaign {rules : Rules} {before after : Run} {event : Event}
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
    | none => simp [History.step, packet] at delivered
    | some message =>
      cases message with
      | append append =>
        cases online : (before.cluster.nodes append.recipient).online <;>
          simp [History.step, packet, online] at delivered
        obtain rfl := delivered
        refine ⟨?_, rfl⟩
        by_cases same : peer = append.recipient
        · subst peer
          by_cases stale : append.term < (before.cluster.nodes append.recipient).hard.term <;>
            simp [Cluster.handleAppend, Cluster.update, Node.receiveAppend, stale] at active
          exact active
        · simpa [Cluster.handleAppend, Cluster.update, same] using active
      | _ => simp [History.step, packet] at delivered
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
    simp only [History.step] at reopened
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
  -- A leader may have moved on to another voter list. To recover its election, follow the
  -- saved win back through the run.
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

  -- A new campaign moves the term forward. Any reply left over from a lower term belongs to
  -- an earlier round.
  have raised := (Run.synced_start_raises_term started).1
  exact ⟨before, launched, prior, later, started, new, sent, fun entry member =>
    UInt64.lt_of_le_of_lt ((prior.disk_terms request.candidate).past entry member) (term ▸ raised)⟩

theorem Run.sent_append_source {rules : Rules} {before after : Run} {peer recipient prev count}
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

theorem Run.leader_ballot_on_disk {rules : Rules} {run : Run} {peer voters campaign won}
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
      -- A reply can sit in the queue through many steps. Extend the path from the original
      -- write by one more event.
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
    | none => simp [History.step, packet] at delivered
    | some message =>
      cases message with
      | append append =>
        cases online : (before.cluster.nodes append.recipient).online <;>
          simp [History.step, packet, online] at delivered
        subst cluster
        by_cases same : leader = append.recipient
        · subst leader
          simp only [Cluster.handleAppend, Cluster.update, ite_true] at active
          have old := (before.cluster.nodes append.recipient).receiveAppend_campaign_keeps_log append campaign active
          refine ⟨?_, by simpa [Cluster.handleAppend, Cluster.update] using congrArg State.term old.1⟩
          simp [Cluster.handleAppend, Cluster.update, Node.receiveAppend] at active ⊢
          simp [active]
        · simp [SameScore, Cluster.handleAppend, Cluster.update, same]
      | _ => simp [History.step, packet] at delivered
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
    simp only [History.step] at reopened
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

  -- Go back to the leader's log when it built the packet. The batch records a slice of that
  -- log.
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

end QuorumKit.Raft.History.Changing
