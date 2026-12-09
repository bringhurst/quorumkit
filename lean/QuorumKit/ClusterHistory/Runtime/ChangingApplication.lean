import QuorumKit.ClusterHistory.Application
import QuorumKit.ClusterHistory.Runtime.ChangingVoters

/-!
# Apply with changing voters

An application reads the next committed entry of a live replica. Going
offline clears its application cursor. Reopen can replay the log once
the replica learns commit again. The history keeps apply records across
that replay.
-/

namespace QuorumKit.ClusterHistory.Changing

structure AppliedRun where
  run : Run := {}
  applied : Peer → Nat := fun _ => 0
  history : List ApplyRecord := []

inductive AppliedRun.Action where
  | raft (event : Event)
  | apply (peer : Peer)

private def AppliedRun.record (app : AppliedRun) (peer : Peer) (entry : Entry) : AppliedRun :=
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
    Changing.step rules before.run event = some after.run ∧ after.history = before.history := by
  cases stepped : Changing.step rules before.run event <;> simp [AppliedRun.step, stepped] at taken
  subst after
  exact ⟨rfl, rfl⟩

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
      obtain ⟨stepped, history⟩ := AppliedRun.raft_result taken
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

/-- Apply and replay agree at each index, across all recorded voter changes. -/
theorem AppliedRun.Reached.apply_records_agree {rules : Rules} {app : AppliedRun} (reached : Reached rules app)
    {a b : ApplyRecord} (first : a ∈ app.history) (second : b ∈ app.history) (index : a.index = b.index) :
    a.entry = b.entry := by
  obtain ⟨x, knownA, atA⟩ := reached.apply_was_committed first
  obtain ⟨y, knownB, atB⟩ := reached.apply_was_committed second
  rw [← index] at atB
  rcases reached.consensus.commit_prefixes_compare knownA knownB with intoB | intoA
  · obtain ⟨fits, value⟩ := List.getElem?_eq_some_iff.mp atA
    have present := (List.prefix_iff_getElem?.mp intoB _ fits).trans (congrArg some value)
    exact Option.some.inj (present.symm.trans atB)
  · obtain ⟨fits, value⟩ := List.getElem?_eq_some_iff.mp atB
    have present := (List.prefix_iff_getElem?.mp intoA _ fits).trans (congrArg some value)
    exact Option.some.inj (atA.symm.trans present)

end QuorumKit.ClusterHistory.Changing
