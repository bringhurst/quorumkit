import QuorumKit.Raft.History.Model.AppendFailure
import QuorumKit.Raft.History.Model.StepFacts

/-!
# The log tip used in elections

A voter compares the last term and index, not the commands themselves.
The model stores that tip next to the whole log. Every write must keep
both views in sync. A heartbeat or a batch that already matches leaves
the tip alone. A batch that replaces a suffix puts the tip at its last
entry. Requests come from another replica's disk, so their last index
fits even when a follower has a shorter log.
-/

namespace QuorumKit.Raft.History

/-- The empty log has term and index zero. The index comparison here uses
natural numbers so it also rules out wrapping the stored index. -/
structure DiskTip (hard : State) (entries : List Entry) : Prop where
  index : hard.lastLogIndex.toNat = entries.length
  term : hard.lastLogTerm = (entries.map Entry.term).getLastD 0

abbrev Node.HasDiskTip (node : Node) : Prop := DiskTip node.hard node.entries

/-- Compare the disk records in the same order as Raft compares their
cached tips. A greater last term wins even if its log is shorter. -/
def LogAtLeastAsCurrent (candidate voter : List Entry) : Prop :=
  (voter.map Entry.term).getLastD 0 < (candidate.map Entry.term).getLastD 0 ∨
    ((voter.map Entry.term).getLastD 0 = (candidate.map Entry.term).getLastD 0 ∧ voter.length ≤ candidate.length)

theorem logIsCurrent_compares_records {voter candidate : Node} {request : VoteRequest}
    (candidateTip : candidate.HasDiskTip) (voterTip : voter.HasDiskTip)
    (term : request.lastLogTerm = candidate.hard.lastLogTerm)
    (index : request.lastLogIndex = candidate.hard.lastLogIndex) :
    logIsCurrent voter.hard request ↔ LogAtLeastAsCurrent candidate.entries voter.entries := by
  simp only [logIsCurrent, LogAtLeastAsCurrent, term, index, UInt64.le_iff_toNat_le,
    candidateTip.term, voterTip.term, candidateTip.index, voterTip.index]

private theorem propose_tip {node next : Node} {voters command}
    (tip : node.HasDiskTip) (written : node.propose voters command = some next) : next.HasDiskTip := by
  unfold Node.propose at written
  cases active : node.campaign <;> simp [active] at written
  rename_i campaign
  obtain ⟨won, written⟩ := written

  -- Build the same local state a leader uses for an append. This connects the cluster's
  -- list to the index stored in hard state.
  let replica : ReplicaState := { hard := node.hard, role := .leader (.stable voters) campaign won }
  change (appendLocal replica maxTerm).bind _ = some next at written
  cases appended : appendLocal replica maxTerm <;> simp [appended] at written
  rename_i updated
  subst next
  obtain ⟨index, term, _, _, _⟩ := appendLocal_extends replica updated maxTerm appended
  exact ⟨by simpa [replica, tip.index] using index, by simpa [replica, List.getLastD_concat] using term⟩

private theorem append_tip {node : Node} {append : Append} (tip : node.HasDiskTip)
    (fits : append.through < 2 ^ 64) : (node.receiveAppend append).HasDiskTip := by
  by_cases stale : append.term < node.hard.term
  · simpa [Node.receiveAppend, Node.planReceive, stepAppend, stale] using tip
  let terms := node.log.mapEntries Entry.term
  let request := append.request.mapEntries Entry.term
  cases planned : planAppend id terms request with
  | none =>
    dsimp only [terms, request] at planned
    exact ⟨by simpa [Node.receiveAppend, Node.planReceive, stepAppend, stale, planned] using tip.index,
      by simpa [Node.receiveAppend, Node.planReceive, stepAppend, stale, planned] using tip.term⟩
  | some edit =>
    obtain ⟨keeps, skips, all, changes⟩ := planAppend_log_counts id terms request edit planned
    simp only [terms, request, Node.log, commandLog, LogView.mapEntries, AppendRequest.mapEntries,
      List.length_map, Nat.sub_zero] at keeps skips all changes
    dsimp only [terms, request] at planned
    have edited : (node.receiveAppend append).entries = edit.log.apply node.entries append.request.entries := by
      simp [Node.receiveAppend, Node.planReceive, stepAppend, stale, planned]
    by_cases matched : edit.log.skip = append.request.entries.length
    · have unchanged : edit.log.apply node.entries append.request.entries = node.entries := by
        simp [LogEdit.apply, all matched, matched]
      have added : (append.request.mapEntries Entry.term).entries.length - edit.log.skip = 0 := by
        simp [AppendRequest.mapEntries, matched]
      constructor
      · simpa only [Node.receiveAppend, Node.planReceive, stepAppend, ite_eq_right stale, planned,
          ite_eq_left added, unchanged] using tip.index
      · simpa only [Node.receiveAppend, Node.planReceive, stepAppend, ite_eq_right stale, planned,
          ite_eq_left added, unchanged] using tip.term
    · have more : edit.log.skip < append.request.entries.length := by omega
      have added : (append.request.mapEntries Entry.term).entries.length - edit.log.skip ≠ 0 := by
        simpa [AppendRequest.mapEntries] using (show append.request.entries.length - edit.log.skip ≠ 0 by omega)
      have length : (node.receiveAppend append).entries.length = append.through := by
        rw [edited]
        simp only [Append.through, LogEdit.apply, List.length_append, List.length_take, List.length_drop]
        rw [Nat.min_eq_left keeps, changes more]
        omega
      have last : ((node.receiveAppend append).entries.map Entry.term).getLastD 0 = request.entries.getLastD 0 := by
        rw [edited]
        have nonempty : append.request.entries ≠ [] := by
          intro empty
          simp [empty] at more
        have lastSome := List.getLast?_eq_some_getLast nonempty
        simp [LogEdit.apply, List.getLast?_drop, request, AppendRequest.mapEntries,
          Nat.not_le_of_gt more, lastSome]
      constructor
      · rw [length]
        simp only [Node.receiveAppend, Node.planReceive, stepAppend, ite_eq_right stale, planned, ite_eq_right added]
        simp only [LogView.mapEntries, Node.log, commandLog, Nat.zero_add, AppendRequest.mapEntries, List.length_map]
        have endIndex : edit.log.keep + (append.request.entries.length - edit.log.skip) = append.through := by
          rw [changes more, Append.through]
          omega
        rw [endIndex]
        exact UInt64.toNat_ofNat_of_lt' fits
      · rw [last]
        simp only [Node.receiveAppend, Node.planReceive, stepAppend, ite_eq_right stale, planned, ite_eq_right added]
        rfl

/-- The partial edit's length fits because the full edit fits. Rebuild
both tip fields from the records that survived. -/
theorem failed_suffix_disk_tip {node stopped : Node} {append : Append} {written : Nat}
    (failed : node.afterFailedAppend append (.suffix written) = some stopped)
    (fits : (node.receiveAppend append).entries.length < 2 ^ 64) : stopped.HasDiskTip := by
  have shorter := (failed_suffix_prefix failed).length_le
  obtain ⟨_, _, rfl⟩ := failed_suffix failed
  exact ⟨UInt64.toNat_ofNat_of_lt' (Nat.lt_of_le_of_lt shorter fits), rfl⟩

theorem failed_append_tip {node stopped : Node} {append : Append} {disk : AppendDisk}
    (tip : node.HasDiskTip) (fits : append.through < 2 ^ 64)
    (failed : node.afterFailedAppend append disk = some stopped) : stopped.HasDiskTip := by
  cases disk with
  | unchanged =>
    simp [Node.afterFailedAppend] at failed
    exact failed.2 ▸ tip
  | termAndVote =>
    simp [Node.afterFailedAppend] at failed
    rw [← failed.2]
    exact ⟨tip.index, tip.term⟩
  | cut kept =>
    -- After an interrupted write the surviving prefix can be shorter. Recompute the tip
    -- from what made it to disk.
    have shorter := (failed_cut_prefix failed).length_le
    obtain ⟨_, rfl⟩ := failed_cut failed
    exact ⟨UInt64.toNat_ofNat_of_lt' (Nat.lt_of_le_of_lt shorter (tip.index ▸ UInt64.toNat_lt _)), rfl⟩
  | suffix written =>
    have full := append_tip tip fits
    exact failed_suffix_disk_tip failed (full.index ▸ UInt64.toNat_lt _)

theorem append_through_le_length {node : Node} {sender recipient prev count append}
    (sent : node.makeAppend sender recipient prev count = some append) : append.through ≤ node.entries.length := by
  obtain ⟨_, _, _, boundary, batch⟩ := Node.makeAppend_source sent
  have within : append.request.prevIndex ≤ node.entries.length := by
    apply Nat.le_of_not_gt
    intro outside
    have positive : append.request.prevIndex ≠ 0 := by omega
    simp [termAt, Node.log, commandLog, positive] at boundary
    have past : node.entries.length ≤ append.request.prevIndex - 1 := by omega
    simp [List.getElem?_eq_none past] at boundary
  simp only [Append.through, batch, List.length_take, List.length_drop]
  omega

/-- Track disk tips and the index limit of packets in flight together.
The receiver may use a packet after the sender has lost its old log. -/
structure LogTips (cluster : Cluster) : Prop where
  disk : ∀ peer, (cluster.nodes peer).HasDiskTip
  queued : ∀ append, Message.append append ∈ cluster.network → append.through < 2 ^ 64

theorem LogTips.initial : LogTips ({} : Cluster) := ⟨fun _ => ⟨rfl, rfl⟩, by simp⟩

private theorem tips_update {cluster peer node} (tips : LogTips cluster) (tip : node.HasDiskTip) :
    LogTips (cluster.update peer node) := by
  refine ⟨?_, tips.queued⟩
  intro id
  by_cases same : id = peer
  · simpa [Cluster.update, same] using tip
  · simpa [Cluster.update, same] using tips.disk id

theorem LogTips.step {voters before after} (tips : LogTips before) (taken : StepFacts voters before after) :
    LogTips after := by
  cases taken with
  | start peer hard campaign started =>
    have ⟨index, term⟩ := startElection_keeps_tip started
    have updated := tips_update (peer := peer) (node := { before.nodes peer with
      hard, campaign := some campaign, matchIndex := fun _ => 0 }) tips
      ⟨by simpa [index] using (tips.disk peer).index, by simpa [term] using (tips.disk peer).term⟩
    refine ⟨?_, ?_⟩
    · intro id
      by_cases same : id = peer <;>
        simpa [Cluster.start, Cluster.saveCampaign, Cluster.update, same] using updated.disk id
    · intro append queued
      rcases List.mem_append.mp queued with new | old
      · obtain ⟨_, _, eq⟩ := List.mem_map.mp new
        cases eq
      · exact tips.queued append old
  | vote peer request _ =>
    have ⟨index, term⟩ := step_keeps_log_tip (before.nodes peer).hard request
    unfold Cluster.handleRequest
    dsimp only
    split
    · exact ⟨(tips_update tips ⟨by simpa [index] using (tips.disk peer).index,
          by simpa [term] using (tips.disk peer).term⟩).disk,
        fun append queued => tips.queued append (by simpa [Cluster.sendGrant, Cluster.update] using queued)⟩
    · exact tips_update tips ⟨by simpa [index] using (tips.disk peer).index,
        by simpa [term] using (tips.disk peer).term⟩
  | grant grant campaign _ _ _ =>
    let c := recordGrant (.stable voters) campaign ⟨grant.voter, grant.term, grant.term, true⟩
    have updated := tips_update (peer := grant.candidate)
      (node := { before.nodes grant.candidate with campaign := some c }) tips (tips.disk grant.candidate)
    exact ⟨updated.disk, updated.queued⟩
  | propose peer _ _ written =>
    have updated := tips_update (peer := peer) tips (propose_tip (tips.disk peer) written)
    exact ⟨updated.disk, updated.queued⟩
  | send sender _ _ _ _ _ _ _ made =>
    refine ⟨tips.disk, ?_⟩
    intro append queued
    rcases List.mem_cons.mp queued with eq | old
    · cases Message.append.inj eq
      exact Nat.lt_of_le_of_lt (append_through_le_length made) ((tips.disk sender).index ▸ UInt64.toNat_lt _)
    · exact tips.queued append old
  | receive append queued =>
    have updated := tips_update (peer := append.recipient) tips
      (append_tip (tips.disk append.recipient) (tips.queued append queued))
    refine ⟨updated.disk, ?_⟩
    intro packet member
    unfold Cluster.handleAppend at member
    dsimp only at member
    split at member <;> exact tips.queued packet (by simpa using member)
  | matchReply append _ _ => exact tips_update tips (tips.disk append.sender)
  | commit peer index _ _ =>
    have updated := tips_update (peer := peer) (node := { before.nodes peer with committed := index }) tips
      (tips.disk peer)
    exact ⟨updated.disk, updated.queued⟩
  | drop slot => exact ⟨tips.disk, fun append queued => tips.queued append
      ((List.eraseIdx_sublist before.network slot).subset queued)⟩
  | crash peer => exact tips_update tips (tips.disk peer)
  | restart peer => exact tips_update tips (tips.disk peer)
  | unchanged => exact tips

theorem LogTips.failed_append {before after slot disk} (tips : LogTips before)
    (taken : failAppend before slot disk = some after) : LogTips after := by
  obtain ⟨append, stopped, queued, _, failed, rfl⟩ := failAppend_result taken
  have fits := tips.queued append (List.mem_of_getElem? queued)
  exact tips_update tips (failed_append_tip (tips.disk append.recipient) fits failed)

/-- The tip used to vote describes the last entry on disk at every point
in the history, including after interrupted suffix writes and replays. -/
theorem StorageReached.disk_tip {voters cluster} (reached : StorageReached voters cluster) (peer : Peer) :
    (cluster.nodes peer).HasDiskTip := by
  have tips : LogTips cluster := by
    induction reached with
    | initial => exact LogTips.initial
    | next _ _ taken ih => exact ih.step (step_facts taken)
    | appendFailure _ _ _ taken ih => exact ih.failed_append taken
  exact tips.disk peer

theorem disk_tip {voters cluster} (reached : Reached voters cluster) (peer : Peer) :
    (cluster.nodes peer).HasDiskTip := reached.with_storage.disk_tip peer

end QuorumKit.Raft.History
