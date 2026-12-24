import QuorumKit.Raft.History.Application.Model
import QuorumKit.Raft.History.Membership.ChangingVoters

/-!
# Apply with changing voters

An application reads the next committed entry of a live replica. Going
offline clears its application cursor. Reopen can replay the log once
the replica learns commit again. The history keeps apply records across
that replay.
-/

namespace QuorumKit.Raft.History.Changing

/-- A synced append followed by an apply failure leaves the accepted log
on disk and stops the replica. Project the event as delivery, immediate
loss of its acknowledgment, and a crash. The three steps are taken
without delivering or counting the acknowledgment. -/
theorem Continues.stop_after_append_apply_failure {rules : Rules} {run : Run} {append : Append} {slot : Nat}
    (queued : run.cluster.network[slot]? = some (.append append))
    (online : (run.cluster.nodes append.recipient).online = true)
    {edit : AppendEdit} (accepted : ((run.cluster.nodes append.recipient).planReceive append).2 = some edit) :
    let node := run.cluster.nodes append.recipient
    Continues rules run { run with cluster := run.cluster.update append.recipient (node.receiveAppend append).afterCrash } := by
  let installed : Run := { run with cluster := run.cluster.handleAppend append }
  have delivery : step rules run (.append slot) = some installed := by
    simp [step, History.step, queued, online, installed]

  let appended := (run.cluster.nodes append.recipient).receiveAppend append
  let muted : Run := { run with cluster := run.cluster.update append.recipient appended }
  have lost : step rules installed (.drop 0) = some muted := by
    simp [step, History.step, installed, Cluster.handleAppend, accepted, muted, appended, Cluster.update]

  have stopped : step rules muted (.crash append.recipient) =
      some { run with cluster := run.cluster.update append.recipient appended.afterCrash } := by
    simp [step, History.step, muted, Cluster.update]
    funext peer
    by_cases same : peer = append.recipient <;> simp [same]
  exact .next (.next (.next .here (.append slot) delivery) (.drop 0) lost) (.crash append.recipient) stopped

structure AppliedRun where
  run : Run := {}
  applied : Peer → Nat := fun _ => 0
  history : List ApplyRecord := []

inductive AppliedRun.Action where
  | raft (event : Event)
  | apply (peer : Peer)

private def AppliedRun.record (app : AppliedRun) (peer : Peer) (entry : Entry) : AppliedRun :=
  -- One application step consumes exactly the next slot. A configuration entry takes a slot
  -- too.
  let index := app.applied peer + 1
  { app with applied := fun id => if id = peer then index else app.applied id,
             history := ⟨peer, index, entry⟩ :: app.history }

def AppliedRun.step (rules : Rules) (app : AppliedRun) : Action → Option AppliedRun
  | .raft event => do
    let run ← Changing.step rules app.run event
    some { app with run, applied := fun peer => if (run.cluster.nodes peer).online then app.applied peer else 0 }
  | .apply peer => do
    let node := app.run.cluster.nodes peer
    if node.online && app.applied peer < node.committed then
      (node.entries[app.applied peer]?).map (app.record peer)
    else none

inductive AppliedRun.Reached (rules : Rules) : AppliedRun → Prop where
  | initial : Reached rules {}
  | next {before after} (prior : Reached rules before) (action : Action)
      (taken : before.step rules action = some after) : Reached rules after

private theorem AppliedRun.raft_result {rules : Rules} {before after : AppliedRun} {event : Event}
    (taken : before.step rules (.raft event) = some after) :
    Changing.step rules before.run event = some after.run ∧ after.history = before.history ∧
      ∀ peer, after.applied peer = if (after.run.cluster.nodes peer).online then before.applied peer else 0 := by
  cases stepped : Changing.step rules before.run event <;> simp [AppliedRun.step, stepped] at taken
  subst after
  exact ⟨rfl, rfl, fun _ => rfl⟩

private theorem AppliedRun.apply_result {rules : Rules} {before after : AppliedRun} {peer : Peer}
    (taken : before.step rules (.apply peer) = some after) :
    ∃ entry, before.applied peer < (before.run.cluster.nodes peer).committed ∧
      (before.run.cluster.nodes peer).entries[before.applied peer]? = some entry ∧ after = before.record peer entry := by
  simp only [AppliedRun.step] at taken
  split at taken
  · rename_i ready
    obtain ⟨entry, present, result⟩ := Option.map_eq_some_iff.mp taken
    exact ⟨entry, by simpa using (Bool.and_eq_true_iff.mp ready).2, present, result.symm⟩
  · contradiction

/-- A local apply does not advance consensus. Each Raft event runs the
same transition as the changing-voter history. -/
theorem AppliedRun.Reached.consensus {rules : Rules} {app : AppliedRun} (reached : Reached rules app) :
    Changing.Reached rules app.run := by
  induction reached with
  | initial => exact .initial
  | next _ action taken known =>
    cases action with
    | raft event => exact .next known event (AppliedRun.raft_result taken).1
    | apply peer =>
      obtain ⟨_, _, _, rfl⟩ := AppliedRun.apply_result taken
      exact known

/-- Carry the application through a Raft-only continuation. Its cursor
can reset on a stop. No new apply is recorded. -/
theorem AppliedRun.Reached.follow_consensus {rules : Rules} {app : AppliedRun} (reached : Reached rules app)
    {run : Run} (continued : Continues rules app.run run) :
    ∃ after, Reached rules after ∧ after.run = run ∧ after.history = app.history ∧
      ∀ peer, after.applied peer ≤ app.applied peer := by
  induction continued with
  | here => exact ⟨app, reached, rfl, rfl, fun _ => Nat.le_refl _⟩
  | @next _ result _ event taken followed =>
    obtain ⟨before, prior, run, history, cursor⟩ := followed
    let after : AppliedRun := { before with
      run := result
      applied := fun peer => if (result.cluster.nodes peer).online then before.applied peer else 0 }
    have stepped : before.step rules (.raft event) = some after := by
      simp [AppliedRun.step, run, taken, after]
    refine ⟨after, .next prior (.raft event) stepped, rfl, history, ?_⟩
    intro peer
    change (if _ then before.applied peer else 0) ≤ app.applied peer
    split
    · exact cursor peer
    · exact Nat.zero_le _

private theorem AppliedRun.Reached.replay_count {rules : Rules} {app : AppliedRun} (reached : Reached rules app)
    (peer : Peer) (online : (app.run.cluster.nodes peer).online = true) (count : Nat)
    (ready : app.applied peer + count ≤ (app.run.cluster.nodes peer).committed) :
    ∃ after, Reached rules after ∧ after.run = app.run ∧ after.applied peer = app.applied peer + count := by
  induction count with
  | zero => exact ⟨app, reached, rfl, rfl⟩
  | succ count replayed =>
    obtain ⟨before, prior, consensus, cursor⟩ := replayed (by omega)
    have next : before.applied peer < (app.run.cluster.nodes peer).committed := by omega
    have raft := reached.consensus
    obtain ⟨record, _, fits, copied⟩ := raft.node_commit_has_prefix raft.safe_history.unique_writes peer (by omega)
    have logFits := List.IsPrefix.length_le copied
    rw [List.length_take_of_le fits] at logFits
    have present : before.applied peer < (app.run.cluster.nodes peer).entries.length := by omega
    let entry := (app.run.cluster.nodes peer).entries[before.applied peer]
    have taken : before.step rules (.apply peer) = some (before.record peer entry) := by
      simp [AppliedRun.step, consensus, online, next, List.getElem?_eq_getElem present, entry]
    exact ⟨_, .next prior (.apply peer) taken, consensus, by simp [AppliedRun.record, cursor, Nat.add_assoc]⟩

/-- From an online cursor, replay reaches any later known committed
index without changing the Raft state. Use this replay to compare a
restored cursor with ordinary apply steps. -/
theorem AppliedRun.Reached.replay_to {rules : Rules} {app : AppliedRun} (reached : Reached rules app)
    (peer : Peer) (online : (app.run.cluster.nodes peer).online = true) {index : Nat}
    (advances : app.applied peer ≤ index) (committed : index ≤ (app.run.cluster.nodes peer).committed) :
    ∃ after, Reached rules after ∧ after.run = app.run ∧ after.applied peer = index := by
  obtain ⟨after, replayed, consensus, cursor⟩ := reached.replay_count peer online (index - app.applied peer) (by omega)
  exact ⟨after, replayed, consensus, by omega⟩

/-- Each apply event names an entry in a recorded commit. A later crash
can clear the cursor and a later vote can change the voters. The commit
and apply records stay in the history. -/
theorem AppliedRun.Reached.apply_was_committed {rules : Rules} {app : AppliedRun} (reached : Reached rules app)
    {applied : ApplyRecord} (member : applied ∈ app.history) :
    ∃ record ∈ app.run.cluster.commits, record.entries[applied.index - 1]? = some applied.entry := by
  induction reached with
  | initial => simp at member
  | @next before after prior action taken known =>
    cases action with
    | raft event =>
      obtain ⟨stepped, history, _⟩ := AppliedRun.raft_result taken
      obtain ⟨record, committed, present⟩ := known (history ▸ member)
      exact ⟨record, (Continues.next .here event stepped).keeps_commits committed, present⟩
    | apply peer =>
      obtain ⟨entry, ready, present, rfl⟩ := AppliedRun.apply_result taken
      rcases List.mem_cons.mp member with rfl | earlier
      · have reached := prior.consensus
        obtain ⟨record, committed, fits, log⟩ := reached.node_commit_has_prefix reached.safe_history.unique_writes peer
          (Nat.lt_of_le_of_lt (Nat.zero_le _) ready)
        have best := List.prefix_iff_eq_take.mp log
        rw [List.length_take_of_le fits] at best
        have atIndex := congrArg (fun entries : List Entry => entries[before.applied peer]?) best
        exact ⟨record, committed, by simpa [AppliedRun.record, List.getElem?_take, ready, present] using atIndex⟩
      · exact known earlier

private theorem AppliedRun.Reached.apply_matches_commit {rules : Rules} {app : AppliedRun}
    (reached : Reached rules app) {applied : ApplyRecord} (member : applied ∈ app.history)
    {record : CommitRecord} (recorded : record ∈ app.run.cluster.commits)
    (fits : applied.index - 1 < record.entries.length) : record.entries[applied.index - 1]? = some applied.entry := by
  obtain ⟨source, committed, entry⟩ := reached.apply_was_committed member
  rcases reached.consensus.commit_prefixes_compare committed recorded with intoRecord | intoSource
  · obtain ⟨inside, value⟩ := List.getElem?_eq_some_iff.mp entry
    exact (List.prefix_iff_getElem?.mp intoRecord _ inside).trans (congrArg some value)
  · rw [List.getElem?_eq_getElem fits]
    exact (List.prefix_iff_getElem?.mp intoSource _ fits).symm.trans entry

/-- Apply and replay agree at each index, across all recorded voter changes. -/
theorem AppliedRun.Reached.apply_records_agree {rules : Rules} {app : AppliedRun} (reached : Reached rules app)
    {a b : ApplyRecord} (first : a ∈ app.history) (second : b ∈ app.history) (index : a.index = b.index) :
    a.entry = b.entry := by
  obtain ⟨record, committed, entry⟩ := reached.apply_was_committed second
  rw [← index] at entry
  exact Option.some.inj ((reached.apply_matches_commit first committed (List.getElem?_eq_some_iff.mp entry).1).symm.trans entry)

private theorem AppliedRun.Reached.applied_record_at {rules : Rules} {app : AppliedRun} (reached : Reached rules app)
    (peer : Peer) {offset : Nat} (covered : offset < app.applied peer) :
    ∃ entry, (⟨peer, offset + 1, entry⟩ : ApplyRecord) ∈ app.history := by
  induction reached with
  | initial => exact (Nat.not_lt_zero _ covered).elim
  | @next before after prior action taken known =>
    cases action with
    | raft event =>
      obtain ⟨_, history, cursor⟩ := AppliedRun.raft_result taken
      rw [history]
      rw [cursor peer] at covered
      split at covered
      · exact known covered
      · exact (Nat.not_lt_zero _ covered).elim
    | apply other =>
      obtain ⟨entry, _, _, rfl⟩ := AppliedRun.apply_result taken
      by_cases same : peer = other
      · subst other
        have advances : offset < before.applied peer + 1 := by simpa [AppliedRun.record] using covered
        rcases Nat.lt_or_eq_of_le (Nat.le_of_lt_succ advances) with earlier | here
        · obtain ⟨previous, applied⟩ := known earlier
          exact ⟨previous, List.mem_cons_of_mem _ applied⟩
        · exact ⟨entry, here ▸ List.mem_cons_self⟩
      · obtain ⟨previous, applied⟩ := known (by simpa [AppliedRun.record, same] using covered)
        exact ⟨previous, List.mem_cons_of_mem _ applied⟩

/-- The apply record at the caller's term and index names the original
write. The caller must still bind that proposal to the request and check
the current cursor before completing it. -/
theorem AppliedRun.Reached.applied_proposal {rules : Rules} {app : AppliedRun} (reached : Reached rules app)
    {write : Proposal} (submitted : write ∈ app.run.cluster.proposals)
    {entry : Entry} (applied : (⟨write.leader, write.prior.length + 1, entry⟩ : ApplyRecord) ∈ app.history)
    (term : entry.term = write.entry.term) :
    entry = write.entry ∧ ∃ record ∈ app.run.cluster.commits, record.entries[write.prior.length]? = some write.entry := by
  obtain ⟨record, recorded, present⟩ := reached.apply_was_committed applied
  simp only [Nat.add_sub_cancel] at present
  obtain ⟨original, member, slot, stored⟩ := reached.consensus.commit_entry_origin recorded present
  have same := reached.consensus.safe_history.unique_writes original member write submitted
    ((congrArg Entry.term stored).trans term) slot
  subst original
  exact ⟨stored.symm, record, recorded, stored ▸ present⟩

/-- Match a successful write to its commit. Use the current apply
cursor and check the term on disk at the request's index. A caller
can use this after replay of an earlier term. -/
theorem AppliedRun.Reached.completed_proposal {rules : Rules} {app : AppliedRun} (reached : Reached rules app)
    {write : Proposal} (submitted : write ∈ app.run.cluster.proposals)
    (applied : write.prior.length < app.applied write.leader)
    (committed : write.prior.length < (app.run.cluster.nodes write.leader).committed)
    {entry : Entry} (stored : (app.run.cluster.nodes write.leader).entries[write.prior.length]? = some entry)
    (term : entry.term = write.entry.term) :
    ∃ record ∈ app.run.cluster.commits, record.entries[write.prior.length]? = some write.entry := by
  obtain ⟨actual, observed⟩ := reached.applied_record_at write.leader applied
  obtain ⟨record, recorded, present⟩ := reached.apply_was_committed observed
  simp only [Nat.add_sub_cancel] at present
  have shared := reached.consensus.known_commit_matches_record recorded write.leader (Nat.succ_le_of_lt committed)
    (Nat.succ_le_of_lt (List.getElem?_eq_some_iff.mp present).1)

  -- Look up the position just after the writer's prior log. This pins the comparison to the
  -- entry it actually added.
  have slot := congrArg (fun entries : List Entry => entries[write.prior.length]?) shared
  have same : some entry = some actual := by simpa [List.getElem?_take, stored, present] using slot
  exact (reached.applied_proposal submitted observed ((congrArg Entry.term (Option.some.inj same)).symm.trans term)).2

/-- A successful write callback observes a cursor past every commit
recorded at invocation. The host links the request to a fresh proposal
and checks the term on disk before returning success. -/
theorem AppliedRun.Reached.completed_proposal_after_invocation {rules : Rules} {invocation : Run} {app : AppliedRun}
    (atInvocation : Changing.Reached rules invocation) (reached : Reached rules app)
    (later : Continues rules invocation app.run) {write : Proposal}
    (fresh : write ∉ invocation.cluster.proposals) (submitted : write ∈ app.run.cluster.proposals)
    (applied : write.prior.length < app.applied write.leader)
    (committed : write.prior.length < (app.run.cluster.nodes write.leader).committed)
    {entry : Entry} (stored : (app.run.cluster.nodes write.leader).entries[write.prior.length]? = some entry)
    (term : entry.term = write.entry.term) {prior : CommitRecord} (earlier : prior ∈ invocation.cluster.commits) :
    prior.entries.length < app.applied write.leader := by
  obtain ⟨record, recorded, present⟩ := reached.completed_proposal submitted applied committed stored term
  exact Nat.lt_of_le_of_lt (later.new_proposal_after_invocation atInvocation fresh submitted recorded present earlier) applied

/-- A capture through the current cursor names one committed prefix.
Every slot in that prefix has an apply record, including after replay. -/
theorem AppliedRun.Reached.capture_prefix {rules : Rules} {app : AppliedRun} (reached : Reached rules app)
    (peer : Peer) (nonempty : 0 < app.applied peer) :
    ∃ record ∈ app.run.cluster.commits, app.applied peer ≤ record.entries.length ∧
      ∀ offset < app.applied peer, ∃ entry, record.entries[offset]? = some entry ∧
        (⟨peer, offset + 1, entry⟩ : ApplyRecord) ∈ app.history := by
  obtain ⟨_, last⟩ := reached.applied_record_at peer (show app.applied peer - 1 < app.applied peer by omega)
  obtain ⟨record, committed, boundary⟩ := reached.apply_was_committed last
  simp only [Nat.add_sub_cancel] at boundary
  have fits := (List.getElem?_eq_some_iff.mp boundary).1
  have length : app.applied peer ≤ record.entries.length := by omega
  refine ⟨record, committed, length, ?_⟩
  intro offset covered
  obtain ⟨entry, applied⟩ := reached.applied_record_at peer covered
  have inside : offset < record.entries.length := Nat.lt_of_lt_of_le covered length
  exact ⟨entry, by simpa using reached.apply_matches_commit applied committed (by simpa using inside), applied⟩

/-- A restored cursor can stand for ordered replay through a committed
image. The apply records in the comparison history are logical records.
The host need not issue those callbacks when it loads the image. -/
theorem AppliedRun.Reached.restore_matches_replay {rules : Rules} {app : AppliedRun} (reached : Reached rules app)
    (peer : Peer) (online : (app.run.cluster.nodes peer).online = true) {index : Nat}
    (advances : app.applied peer ≤ index) (committed : index ≤ (app.run.cluster.nodes peer).committed)
    {record : CommitRecord} (recorded : record ∈ app.run.cluster.commits) (fits : index ≤ record.entries.length) :
    ∃ after, Reached rules after ∧ after.run = app.run ∧ after.applied peer = index ∧
      ∀ offset < index, ∃ entry, record.entries[offset]? = some entry ∧
        (⟨peer, offset + 1, entry⟩ : ApplyRecord) ∈ after.history := by
  obtain ⟨after, replayed, consensus, cursor⟩ := reached.replay_to peer online advances committed
  refine ⟨after, replayed, consensus, cursor, ?_⟩
  intro offset covered
  obtain ⟨entry, applied⟩ := replayed.applied_record_at peer (cursor.symm ▸ covered)
  have atIndex := replayed.apply_matches_commit applied (consensus.symm ▸ recorded)
    (by simpa using Nat.lt_of_lt_of_le covered fits)
  exact ⟨entry, by simpa using atIndex, applied⟩

end QuorumKit.Raft.History.Changing
