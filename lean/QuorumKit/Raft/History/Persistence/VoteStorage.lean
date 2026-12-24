import QuorumKit.Raft.History.Model.VoteHistory

/-!
# Vote delivery through storage

A serialized voter decides the new term and vote before doing I/O. A
successful write makes both durable before the reply can leave. If the
write fails, the voter stops. Reopen may find the old pair or the new
pair. In either case the voter sent no reply. Term and vote must change
together on disk for this model to apply.

This is the completed call boundary for a regular RequestVote. It models
storage results, with a failed voter projected to an offline replica.
It does not model the file format, C calls, or peer authentication.
-/

namespace QuorumKit.Raft.History

inductive VoteWrite where
  /-- The new pair is durable. No write is needed if it did not change. -/
  | written
  | lost
  | survived

private def stopAfterVote (cluster : Cluster) (voter : Peer) (request : VoteRequest) : Cluster :=
  let node := cluster.nodes voter
  let (hard, granted) := QuorumKit.Raft.step node.hard request
  let stopped := cluster.update voter { node.afterCrash with hard }
  -- This record tracks the vote on disk. It is not a network grant.
  if granted then { stopped with grants := ⟨voter, request.term, request.candidate⟩ :: cluster.grants }
  else stopped

def deliverVote (cluster : Cluster) (slot : Nat) (write : VoteWrite) : Option Cluster := do
  let .request voter request ← cluster.network[slot]? | none
  let node := cluster.nodes voter
  if !node.online then none else
    let hard := (QuorumKit.Raft.step node.hard request).1
    let changed := hard.term != node.hard.term || hard.votedFor != node.hard.votedFor
    match write with
    | .written => some (cluster.handleRequest voter request)
    | .lost => if changed then some (cluster.update voter node.afterCrash) else none
    | .survived => if changed then some (stopAfterVote cluster voter request) else none

theorem deliverVote_keeps_writes {cluster after slot write}
    (taken : deliverVote cluster slot write = some after) :
    after.proposals = cluster.proposals ∧ after.commits = cluster.commits := by
  cases queued : cluster.network[slot]? with
  | none => simp [deliverVote, queued] at taken
  | some message =>
    cases message with
    | request voter request =>
      by_cases online : (cluster.nodes voter).online = true
      · cases write <;> simp [deliverVote, queued, online] at taken
        · rw [← taken]
          unfold Cluster.handleRequest
          dsimp only
          split <;> exact ⟨rfl, rfl⟩
        · rw [← taken.2]
          exact ⟨rfl, rfl⟩
        · rw [← taken.2]
          unfold stopAfterVote
          dsimp only
          split <;> exact ⟨rfl, rfl⟩
      · simp [deliverVote, queued, online] at taken
    | _ => simp [deliverVote, queued] at taken

/-- The `receiveVote` used by the native export computes the same term,
vote, and grant as the serialized storage model. The native role can
also change. -/
theorem receiveVote_projects (state : ReplicaState) (request : VoteRequest) :
    let (next, granted) := receiveVote state request
    (next.hard, granted) = QuorumKit.Raft.step state.hard request := by
  simp only [receiveVote]
  split <;> rfl

private theorem surviving_vote_stops {voters : List Peer} {cluster : Cluster} {voter : Peer}
    {request : VoteRequest} {slot : Nat}
    (queued : cluster.network[slot]? = some (.request voter request))
    (online : (cluster.nodes voter).online = true) :
    Continues voters cluster (stopAfterVote cluster voter request) := by
  let updated := cluster.handleRequest voter request
  have delivered : step voters cluster (.request slot) = some updated := by
    simp [step, queued, online, updated]

  cases granted : (QuorumKit.Raft.step (cluster.nodes voter).hard request).2 with
  | false =>
    have crashed : step voters updated (.crash voter) =
        some (cluster.update voter { (cluster.nodes voter).afterCrash with
          hard := (QuorumKit.Raft.step (cluster.nodes voter).hard request).1 }) := by
      simp [step, updated, Cluster.handleRequest, granted, Cluster.update, Node.afterCrash]
      funext id
      by_cases same : id = voter <;> simp [same]
    simpa [stopAfterVote, granted] using Continues.next (Continues.next .here (.request slot) delivered)
      (.crash voter) crashed
  | true =>
    let dropped := { updated with network := cluster.network }
    have lostReply : step voters updated (.drop 0) = some dropped := by
      simp [step, dropped, updated, Cluster.handleRequest, granted, Cluster.sendGrant, Cluster.update]
    have crashed : step voters dropped (.crash voter) =
        some { cluster.update voter { (cluster.nodes voter).afterCrash with
          hard := (QuorumKit.Raft.step (cluster.nodes voter).hard request).1 } with
          grants := ⟨voter, request.term, request.candidate⟩ :: cluster.grants } := by
      simp [step, dropped, updated, Cluster.handleRequest, granted, Cluster.sendGrant, Cluster.update, Node.afterCrash]
      funext id
      by_cases same : id = voter <;> simp [same]
    simpa [stopAfterVote, granted] using Continues.next
      (Continues.next (Continues.next .here (.request slot) delivered) (.drop 0) lostReply) (.crash voter) crashed

/-- The vote call refines the fixed voter history at its return boundary.
If the write fails and survives, the abstract vote happens and any new
reply is dropped before it can be counted. If it fails and is lost, the
replica crashes without taking the vote step. -/
theorem deliverVote_refines {voters cluster after slot write}
    (taken : deliverVote cluster slot write = some after) : Continues voters cluster after := by
  cases queued : cluster.network[slot]? with
  | none => simp [deliverVote, queued] at taken
  | some message =>
    cases message with
    | request voter request =>
      cases online : (cluster.nodes voter).online with
      | false => simp [deliverVote, queued, online] at taken
      | true =>
        cases write with
        | written =>
          simp [deliverVote, queued, online] at taken
          exact .next .here (.request slot) (by simpa [step, queued, online] using taken)
        | lost =>
          simp [deliverVote, queued, online] at taken
          exact .next .here (.crash voter) (by simpa [step] using taken.2)
        | survived =>
          simp [deliverVote, queued, online] at taken
          exact taken.2 ▸ surviving_vote_stops queued online
    | grant _ | append _ | acknowledged _ => simp [deliverVote, queued] at taken

private theorem surviving_vote_ledger {cluster : Cluster} (sound : GrantHistory.Ledger cluster)
    (voter : Peer) (request : VoteRequest) : GrantHistory.Ledger (stopAfterVote cluster voter request) := by
  let delivered := cluster.handleRequest voter request
  have oldMessages : ∀ g, Message.grant g ∈ cluster.network → Message.grant g ∈ delivered.network := by
    intro g mem
    unfold delivered Cluster.handleRequest
    dsimp only
    split
    · exact List.mem_cons_of_mem _ mem
    · exact mem
  have stopped := ((sound.request (voter := voter) (request := request)).replaceNetwork _ oldMessages).crash voter
  apply stopped.same_state
  · funext id
    cases granted : (QuorumKit.Raft.step (cluster.nodes voter).hard request).2 <;> by_cases here : id = voter <;>
      simp [here, granted, stopAfterVote, Cluster.handleRequest, Cluster.sendGrant, Cluster.update, Node.afterCrash]
  · cases granted : (QuorumKit.Raft.step (cluster.nodes voter).hard request).2 <;>
      simp [granted, stopAfterVote, Cluster.update]
  · cases granted : (QuorumKit.Raft.step (cluster.nodes voter).hard request).2 <;>
      simp [granted, stopAfterVote, Cluster.handleRequest, Cluster.sendGrant, Cluster.update]

/-- Deliver votes without choosing election quorums. Even a grant kept on
disk after an error agrees with past grants and leaves no queued reply. -/
theorem GrantHistory.Ledger.deliverVote {cluster after slot write} (sound : GrantHistory.Ledger cluster)
    (taken : History.deliverVote cluster slot write = some after) : GrantHistory.Ledger after := by
  cases queued : cluster.network[slot]? with
  | none => simp [History.deliverVote, queued] at taken
  | some message =>
    cases message with
    | request voter request =>
      cases online : (cluster.nodes voter).online with
      | false => simp [History.deliverVote, queued, online] at taken
      | true =>
        cases write with
        | written =>
          simp [History.deliverVote, queued, online] at taken
          exact taken ▸ sound.request
        | lost =>
          simp [History.deliverVote, queued, online] at taken
          exact taken.2 ▸ sound.crash voter
        | survived =>
          simp [History.deliverVote, queued, online] at taken
          exact taken.2 ▸ surviving_vote_ledger sound voter request
    | grant _ | append _ | acknowledged _ => simp [History.deliverVote, queued] at taken

/-- Voting preserves the records and their tip. A failed vote write can
stop the replica and clear its known commit index. -/
theorem deliverVote_log_and_commit {cluster after slot write}
    (taken : deliverVote cluster slot write = some after) (peer : Peer) :
    (after.nodes peer).diskLog = (cluster.nodes peer).diskLog ∧
      ((after.nodes peer).committed = (cluster.nodes peer).committed ∨
        (after.nodes peer).committed = 0 ∧ (after.nodes peer).campaign = none) := by
  cases queued : cluster.network[slot]? with
  | none => simp [deliverVote, queued] at taken
  | some message =>
    cases message with
    | request voter request =>
      cases online : (cluster.nodes voter).online with
      | false => simp [deliverVote, queued, online] at taken
      | true =>
        -- A vote can change the term on disk. The last log entry stays in place, so its
        -- term and index are still available after a crash.
        have ⟨index, term⟩ := step_keeps_log_tip (cluster.nodes voter).hard request
        cases write with
        | written =>
          simp [deliverVote, queued, online] at taken
          subst after
          cases granted : (QuorumKit.Raft.step (cluster.nodes voter).hard request).2 <;> by_cases same : peer = voter <;>
            simp [Cluster.handleRequest, Cluster.sendGrant, Cluster.update, granted, same, Node.diskLog, index, term]
        | lost =>
          simp [deliverVote, queued, online] at taken
          rw [← taken.2]
          by_cases same : peer = voter <;> simp [Cluster.update, Node.afterCrash, same, Node.diskLog]
        | survived =>
          simp [deliverVote, queued, online] at taken
          rw [← taken.2]
          cases granted : (QuorumKit.Raft.step (cluster.nodes voter).hard request).2 <;> by_cases same : peer = voter <;>
            simp [stopAfterVote, Cluster.update, Node.afterCrash, granted, same, Node.diskLog, index, term]
    | _ => simp [deliverVote, queued] at taken

theorem deliverVote_keeps_disk_log {cluster after slot write}
    (taken : deliverVote cluster slot write = some after) (peer : Peer) :
    (after.nodes peer).diskLog = (cluster.nodes peer).diskLog :=
  (deliverVote_log_and_commit taken peer).1

private theorem request_keeps_active_campaign (cluster : Cluster) (voter : Peer) (request : VoteRequest)
    (peer : Peer) {campaign : Campaign} (active : ((cluster.handleRequest voter request).nodes peer).campaign = some campaign) :
    (cluster.nodes peer).campaign = some campaign ∧
      ((cluster.handleRequest voter request).nodes peer).hard.term = (cluster.nodes peer).hard.term ∧
      ((cluster.handleRequest voter request).nodes peer).matchIndex = (cluster.nodes peer).matchIndex := by
  by_cases same : peer = voter
  · subst peer
    by_cases term : (QuorumKit.Raft.step (cluster.nodes voter).hard request).1.term = (cluster.nodes voter).hard.term
    all_goals cases granted : (QuorumKit.Raft.step (cluster.nodes voter).hard request).2 <;>
      simp [Cluster.handleRequest, Cluster.sendGrant, Cluster.update, granted, term] at active ⊢
    all_goals simp [active]
  · cases granted : (QuorumKit.Raft.step (cluster.nodes voter).hard request).2 <;>
      simpa [Cluster.handleRequest, Cluster.sendGrant, Cluster.update, granted, same] using active

/-- A required write can fail after advancing the term on disk. No
vote delivery moves the durable term back. -/
theorem deliverVote_term_monotone {cluster after slot write}
    (taken : deliverVote cluster slot write = some after) (peer : Peer) :
    (cluster.nodes peer).hard.term ≤ (after.nodes peer).hard.term := by
  cases queued : cluster.network[slot]? with
  | none => simp [deliverVote, queued] at taken
  | some message =>
    cases message with
    | request voter request =>
      cases online : (cluster.nodes voter).online with
      | false => simp [deliverVote, queued, online] at taken
      | true =>
        have raised := step_term_monotone (cluster.nodes voter).hard request
        cases write with
        | written =>
          simp [deliverVote, queued, online] at taken
          subst after
          cases granted : (QuorumKit.Raft.step (cluster.nodes voter).hard request).2 <;> by_cases same : peer = voter <;>
            simp [Cluster.handleRequest, Cluster.sendGrant, Cluster.update, granted, same, raised]
        | lost =>
          simp [deliverVote, queued, online] at taken
          rw [← taken.2]
          by_cases same : peer = voter <;> simp [Cluster.update, Node.afterCrash, same]
        | survived =>
          simp [deliverVote, queued, online] at taken
          rw [← taken.2]
          cases granted : (QuorumKit.Raft.step (cluster.nodes voter).hard request).2 <;> by_cases same : peer = voter <;>
            simp [stopAfterVote, Cluster.update, Node.afterCrash, granted, same, raised]
    | _ => simp [deliverVote, queued] at taken

/-- Vote delivery leaves an active ballot in its term with its match
scores unchanged. A write failure stops the voter and ends its ballot. -/
theorem deliverVote_keeps_active_campaign {cluster after slot write}
    (taken : deliverVote cluster slot write = some after) {peer : Peer} {campaign : Campaign}
    (active : (after.nodes peer).campaign = some campaign) :
    (cluster.nodes peer).campaign = some campaign ∧ (after.nodes peer).hard.term = (cluster.nodes peer).hard.term ∧
      (after.nodes peer).matchIndex = (cluster.nodes peer).matchIndex := by
  cases queued : cluster.network[slot]? with
  | none => simp [deliverVote, queued] at taken
  | some message =>
    cases message with
    | request voter request =>
      cases online : (cluster.nodes voter).online with
      | false => simp [deliverVote, queued, online] at taken
      | true =>
        cases write with
        | written =>
          simp [deliverVote, queued, online] at taken
          subst after
          exact request_keeps_active_campaign cluster voter request peer active
        | lost =>
          simp [deliverVote, queued, online] at taken
          rw [← taken.2] at active ⊢
          by_cases same : peer = voter <;> simp [Cluster.update, Node.afterCrash, same] at active ⊢
          exact active
        | survived =>
          simp [deliverVote, queued, online] at taken
          rw [← taken.2] at active ⊢
          cases granted : (QuorumKit.Raft.step (cluster.nodes voter).hard request).2 <;> by_cases same : peer = voter <;>
            simp [stopAfterVote, granted, Cluster.update, Node.afterCrash, same] at active ⊢
          all_goals exact active
    | _ => simp [deliverVote, queued] at taken

/-- A vote delivery can add a disk grant. It never removes an earlier one. -/
theorem deliverVote_keeps_grants {cluster after slot write}
    (taken : deliverVote cluster slot write = some after) : cluster.grants ⊆ after.grants := by
  cases queued : cluster.network[slot]? with
  | none => simp [deliverVote, queued] at taken
  | some message =>
    cases message with
    | request voter request =>
      cases online : (cluster.nodes voter).online with
      | false => simp [deliverVote, queued, online] at taken
      | true =>
        cases write with
        | written =>
          simp [deliverVote, queued, online] at taken
          subst after
          simp only [Cluster.handleRequest]
          split
          · exact fun _ member => List.mem_cons_of_mem _ member
          · exact fun _ member => member
        | lost =>
          simp [deliverVote, queued, online] at taken
          rw [← taken.2]
          exact fun _ member => member
        | survived =>
          simp [deliverVote, queued, online] at taken
          rw [← taken.2]
          simp only [stopAfterVote]
          split
          · exact fun _ member => List.mem_cons_of_mem _ member
          · exact fun _ member => member
    | grant _ | append _ | acknowledged _ => simp [deliverVote, queued] at taken

/-- A storage failure cannot publish a reply, even if the vote survives. -/
theorem failed_vote_sends_nothing {cluster after slot write} (failed : write ≠ .written)
    (taken : deliverVote cluster slot write = some after) : after.network = cluster.network := by
  cases queued : cluster.network[slot]? with
  | none => simp [deliverVote, queued] at taken
  | some message =>
    cases message with
    | request voter request =>
      cases online : (cluster.nodes voter).online with
      | false => simp [deliverVote, queued, online] at taken
      | true =>
        cases write with
        | written => contradiction
        | lost =>
          simp [deliverVote, queued, online] at taken
          rw [← taken.2]
          rfl
        | survived =>
          simp [deliverVote, queued, online] at taken
          rw [← taken.2]
          simp only [stopAfterVote]
          split <;> rfl
    | grant _ | append _ | acknowledged _ => simp [deliverVote, queued] at taken

/-- The voter leaves the queue alone or adds one grant. -/
theorem deliverVote_network {cluster after slot write}
    (taken : deliverVote cluster slot write = some after) :
    after.network = cluster.network ∨ ∃ grant, after.network = .grant grant :: cluster.network := by
  by_cases synced : write = .written
  · subst write
    cases selected : cluster.network[slot]? with
    | none => simp [deliverVote, selected] at taken
    | some message =>
      cases message with
      | request voter vote =>
        cases online : (cluster.nodes voter).online <;> simp [deliverVote, selected, online] at taken
        subst after
        unfold Cluster.handleRequest
        dsimp only
        split
        · exact Or.inr ⟨_, rfl⟩
        · exact Or.inl rfl
      | _ => simp [deliverVote, selected] at taken
  · exact Or.inl (failed_vote_sends_nothing synced taken)

/-- Only grant replies can be added by the voter. -/
theorem deliverVote_packet_source {cluster after slot write packet}
    (taken : deliverVote cluster slot write = some after) (notGrant : ∀ grant, packet ≠ .grant grant)
    (queued : packet ∈ after.network) : packet ∈ cluster.network := by
  rcases deliverVote_network taken with same | ⟨grant, sent⟩
  · rwa [same] at queued
  · simpa [sent, notGrant grant] using queued

theorem deliverVote_request_source {cluster after slot write peer request}
    (taken : deliverVote cluster slot write = some after)
    (queued : Message.request peer request ∈ after.network) : Message.request peer request ∈ cluster.network :=
  deliverVote_packet_source taken (by simp) queued

/-- A new network grant came from the selected request. The voter has
compared the request with its disk tip and synced the term and vote.
The history records the same grant. -/
theorem delivered_grant_was_synced {cluster after slot write grant}
    (taken : deliverVote cluster slot write = some after)
    (sent : after.network = .grant grant :: cluster.network) :
    write = .written ∧
      (∃ request, cluster.network[slot]? = some (.request grant.voter request) ∧
        request.term = grant.term ∧ request.candidate = grant.candidate ∧
        logIsCurrent (cluster.nodes grant.voter).hard request) ∧
      after.grants = grant :: cluster.grants ∧
      (after.nodes grant.voter).hard.term = grant.term ∧
      (after.nodes grant.voter).hard.votedFor = some grant.candidate := by
  have grew : after.network ≠ cluster.network := by
    intro unchanged
    have lengths := congrArg List.length (sent.symm.trans unchanged)
    simp at lengths

  -- How do we know the write finished? We saw the network grow. A failed write queues no
  -- reply.
  have synced : write = .written := by
    by_cases success : write = .written
    · exact success
    · exact (grew (failed_vote_sends_nothing success taken)).elim
  subst write
  cases queued : cluster.network[slot]? with
  | none => simp [deliverVote, queued] at taken
  | some message =>
    cases message with
    | grant _ | append _ | acknowledged _ => simp [deliverVote, queued] at taken
    | request voter request =>
      cases online : (cluster.nodes voter).online with
      | false => simp [deliverVote, queued, online] at taken
      | true =>
        simp [deliverVote, queued, online] at taken
        subst after
        cases granted : (QuorumKit.Raft.step (cluster.nodes voter).hard request).2 with
        | false => exact (grew (by simp [Cluster.handleRequest, granted, Cluster.update])).elim
        | true =>
          have same : (⟨voter, request.term, request.candidate⟩ : Grant) = grant := by
            simpa [Cluster.handleRequest, granted, Cluster.sendGrant, Cluster.update] using sent
          subst grant
          have recorded := step_grant_records_vote (cluster.nodes voter).hard request granted
          have current := (step_grant_needs_current_term_and_log (cluster.nodes voter).hard request granted).2
          refine ⟨rfl, ⟨request, rfl, rfl, rfl, current⟩, ?_, ?_⟩
          · simp [Cluster.handleRequest, granted, Cluster.sendGrant, Cluster.update]
          · simpa [Cluster.handleRequest, granted, Cluster.sendGrant, Cluster.update] using recorded

/-- A new ledger entry comes from a request that passed the log check.
The vote write can survive an error and leave no reply to trace. -/
theorem deliverVote_new_grant {cluster after slot write grant}
    (taken : deliverVote cluster slot write = some after)
    (recorded : grant ∈ after.grants) (new : grant ∉ cluster.grants) :
    after.grants = grant :: cluster.grants ∧ (after.nodes grant.voter).hard.term = grant.term ∧
      ∃ request, cluster.network[slot]? = some (.request grant.voter request) ∧
        request.term = grant.term ∧ request.candidate = grant.candidate ∧
        logIsCurrent (cluster.nodes grant.voter).hard request := by
  cases queued : cluster.network[slot]? with
  | none => simp [deliverVote, queued] at taken
  | some message =>
    cases message with
    | request voter request =>
      by_cases online : (cluster.nodes voter).online = true
      · cases granted : (QuorumKit.Raft.step (cluster.nodes voter).hard request).2
        all_goals
          cases write <;> simp [deliverVote, queued, online] at taken
          all_goals
            first | rw [← taken] at recorded ⊢ | rw [← taken.2] at recorded ⊢
            simp [Cluster.handleRequest, stopAfterVote, granted, Cluster.sendGrant, Cluster.update] at recorded ⊢
          all_goals
            first
            | exact (new recorded).elim
            | rcases recorded with rfl | old
              · refine ⟨rfl, ?_, request, ⟨rfl, rfl⟩, rfl, rfl,
                  (step_grant_needs_current_term_and_log (cluster.nodes voter).hard request granted).2⟩
                simpa using (step_grant_records_vote _ _ granted).1
              · exact (new old).elim
      · simp [deliverVote, queued, online] at taken
    | _ => simp [deliverVote, queued] at taken

end QuorumKit.Raft.History
