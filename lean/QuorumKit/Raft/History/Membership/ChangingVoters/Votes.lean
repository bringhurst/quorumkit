import QuorumKit.Raft.History.Membership.ChangingVoters.Model

/-!
# Trace requests and grants to disk
-/

namespace QuorumKit.Raft.History.Changing

theorem Run.start_packet_source {run after : Run} {rules : Rules} {peer write packet}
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

inductive PacketSource (before after : Run) : Event → Message → Prop where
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
theorem packet_source {rules : Rules} {before after : Run} {event : Event} {packet : Message}
    (taken : step rules before event = some after) (queued : packet ∈ after.cluster.network) :
    PacketSource before after event packet := by
  cases event <;> simp only [step] at taken
  case start =>
    rcases Run.start_packet_source taken queued with old | ⟨_, _, rfl⟩
    · exact .queued old
    · exact .request
  case request =>
    -- Open the request delivery step to find the voter and the write to its disk.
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
    | none => simp [History.step, selected] at delivered
    | some message =>
      cases message with
      | append append =>
        cases online : (before.cluster.nodes append.recipient).online <;>
          simp [History.step, selected, online] at delivered
        subst cluster
        cases planned : ((before.cluster.nodes append.recipient).planReceive append).2 with
        | none => exact .queued (by simpa [Cluster.handleAppend, planned] using queued)
        | some edit =>
          simp [Cluster.handleAppend, planned] at queued
          rcases queued with rfl | old
          · exact .acknowledged selected planned rfl
          · exact .queued old
      | _ => simp [History.step, selected] at delivered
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
    simp only [History.step] at reopened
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

theorem step_grants_subset {rules : Rules} {before after : Run} {event : Event}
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

  -- Trace the durable grant back to the request. Its term and owner tell us which campaign
  -- can count the reply.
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

theorem Run.start_keeps_disk_log {rules : Rules} {before after : Run} {peer write}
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
  -- Find the start of this campaign. The log tip in the vote request comes from that
  -- moment.
  obtain ⟨starting, launched, _, prior, later, started, _, _, _, _, term, _, tipTerm, tipIndex, current⟩ :=
    reached.new_grant_compares_campaign_tip delivered sent
  exact ⟨starting, launched, prior, later, started, term,
    (logIsCurrent_compares_records (prior.disk_tip grant.candidate) (reached.disk_tip grant.voter) tipTerm tipIndex).mp current⟩

theorem Run.start_grant_on_disk {rules : Rules} {before after : Run} {peer write grant}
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

theorem vote_step_at_grant {rules : Rules} {before after : Run} {event : Event} {grant : Grant}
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

theorem step_remote_grant_request {rules : Rules} {before after : Run} {event grant}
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

    -- Project the live ballot down to its campaign. This lets us follow a counted vote even
    -- while tracking the voter list separately.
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

theorem step_keeps_ballots_at_term {rules : Rules} {before after : Run} {event : Event}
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
    | none => simp [History.step, packet] at sent
    | some message =>
      cases message with
      | append append =>
        cases online : (before.cluster.nodes append.recipient).online with
        | false => simp [History.step, packet, online] at sent
        | true =>
          simp [History.step, packet, online] at sent
          subst cluster
          let node := before.cluster.nodes append.recipient
          exact known.update (fun campaign active => ⟨node.receiveAppend_campaign append campaign active,
            congrArg State.term (node.receiveAppend_campaign_keeps_log append campaign active).1⟩)
      | _ => simp [History.step, packet] at sent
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
    simp only [History.step] at reopened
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

end QuorumKit.Raft.History.Changing
