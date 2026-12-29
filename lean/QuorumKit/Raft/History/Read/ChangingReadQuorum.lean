import QuorumKit.Raft.History.Client.ChangingClients
import QuorumKit.Raft.History.Read.ReadQuorum

/-!
# Checking a read fence across voter changes

The leader starts a round after applying its term barrier. A successful
check uses the same driver, term, and voter index. Both views find their
last configuration in the committed prefix through that index. The
native voter index may be the snapshot base.
-/

namespace QuorumKit.Raft.History.Changing

/-- A learned commit that covers an entry in the node's term has that
term. The source commit cannot come from a newer term, and the entry
cannot have a term newer than the commit that included it. -/
theorem Reached.barrier_commit_term {rules : Rules} {run : Run} (reached : Reached rules run)
    (peer : Peer) {offset : Nat} {entry : Entry}
    (committed : offset < (run.cluster.nodes peer).committed)
    (present : (run.cluster.nodes peer).entries[offset]? = some entry)
    (term : entry.term = (run.cluster.nodes peer).hard.term) :
    ∃ record ∈ run.cluster.commits, record.term = entry.term := by
  obtain ⟨record, known, upper, length, _⟩ := reached.learned_commit_term reached.safe_history.unique_writes peer
    (Nat.zero_lt_of_lt committed)
  have same := reached.known_commit_matches_record known peer (Nat.le_refl _) length
  have slot := congrArg (fun entries : List Entry => entries[offset]?) same
  rw [List.getElem?_take_of_lt committed, List.getElem?_take_of_lt committed, present] at slot
  obtain ⟨before, _, prior, _, _, choice⟩ := reached.commit_has_quorum known

  -- Find this entry on the writer's disk. Its term cannot exceed the term that the writer
  -- had reached.
  have onWriter := List.mem_of_getElem? slot.symm
  rw [choice.chosen] at onWriter
  have lower := (prior.disk_terms record.leader).past entry ((List.take_prefix _ _).subset onWriter)
  exact ⟨record, known, UInt64.le_antisymm (term.symm ▸ upper) (choice.term ▸ lower)⟩

/-- The two logical views recover the same voters from the prefix
through the common native index. This index can be later than the
last configuration entry when a snapshot has covered it. -/
theorem Continues.read_voters_unchanged {rules : Rules} {arrived checked : Run}
    (path : Continues rules arrived checked) (leader : Peer) {campaign : Campaign}
    (active : (checked.cluster.nodes leader).campaign = some campaign)
    (term : (arrived.cluster.nodes leader).hard.term = (checked.cluster.nodes leader).hard.term)
    {keep : Nat} (firstIndex : (rules.membership (arrived.cluster.nodes leader)).index ≤ keep)
    (nextIndex : (rules.membership (checked.cluster.nodes leader)).index ≤ keep)
    (startLength : keep ≤ (arrived.cluster.nodes leader).entries.length)
    (committed : keep ≤ (arrived.cluster.nodes leader).committed) :
    rules.membership (arrived.cluster.nodes leader) = rules.membership (checked.cluster.nodes leader) := by
  let start := arrived.cluster.nodes leader
  let stop := checked.cluster.nodes leader
  have prefixThrough := path.commit_prefix_in_campaign leader term active
  have keeps : start.entries.take keep <+: stop.entries :=
    (List.take_prefix_take_left committed).trans (prefixThrough.trans (List.take_prefix _ _))
  have taken := List.prefix_iff_eq_take.mp keeps
  rw [List.length_take_of_le startLength] at taken
  have stopLength := keeps.length_le
  rw [List.length_take_of_le startLength] at stopLength
  have sameSlots : (rules.slots start).take keep = (rules.slots stop).take keep := by
    simpa [Rules.slots] using congrArg (List.map fun entry : Entry => (rules.decode entry.command).configuration) taken
  have first : MembershipLog.recover rules.base ((rules.slots start).take keep) = rules.membership start := by
    apply MembershipLog.recover_take
    · simpa [Rules.slots] using startLength
    · simpa [start, Rules.membership, Rules.base] using firstIndex
  have second : MembershipLog.recover rules.base ((rules.slots stop).take keep) = rules.membership stop := by
    apply MembershipLog.recover_take
    · simpa [Rules.slots] using stopLength
    · simpa [stop, Rules.membership, Rules.base] using nextIndex
  rw [← first, ← second, sameSlots]

/-- The native view comes from the worker that owns the replica. The
barrier entry is the leader's no-op. A stable read starts after the
last configuration has committed. -/
structure ReadView (rules : Rules) (run : Run) (peer : Peer) (view : ReadQuorum.View) : Prop where
  term : view.term = (run.cluster.nodes peer).hard.term
  index : (rules.membership (run.cluster.nodes peer)).index ≤ view.configuration
  tip : view.configuration ≤ (run.cluster.nodes peer).entries.length
  leading : view.leader = true → ∃ campaign, (run.cluster.nodes peer).campaign = some campaign ∧
    elected (run.startingVoters peer) campaign = true
  stable : view.changingVoters = false → view.configuration ≤ (run.cluster.nodes peer).committed
  applied : view.applied ≤ (run.cluster.nodes peer).committed

/-- A fresh round covers every commit at invocation. The reader can
use that floor for the application or the voter list. A learner still
catching up has no vote in this round. -/
theorem checked_read_floor {rules : Rules} {invoked arrived : Run} {sample : AppliedRun}
    (atInvocation : Reached rules invoked)
    (request : Continues rules invoked arrived) (confirm : Continues rules arrived sample.run)
    (leader : Peer) {start current : ReadQuorum.View} (startView : ReadView rules arrived leader start)
    (sampleView : ReadView rules sample.run leader current) (applied : current.applied = sample.applied leader)
    {expectedTerm : UInt64} {barrier counter : Nat} {fence : ReadQuorum.Fence}
    (barrierEntry : 0 < barrier → ∃ entry, (arrived.cluster.nodes leader).entries[barrier - 1]? = some entry ∧
      entry.term = start.term)
    (began : ReadQuorum.begin start expectedTerm barrier (arrived.cluster.nodes leader).committed counter = some fence)
    {streams : Peer → AppendFlights} {sent : Peer → Nat → Append → Prop}
    (checked : ReadQuorum.checkFor (rules.membership (sample.run.cluster.nodes leader)).configuration
      leader current fence streams = true)
    (contacts : ∀ peer, (streams peer).ContactsAfter fence.sentThrough (sent peer)
      (fun _ packet => FreshAppendTrace rules arrived sample.run leader peer fence.term packet)) :
    0 < sample.applied leader ∧ (committedEntries invoked.cluster.commits).length ≤ sample.applied leader := by
  unfold ReadQuorum.begin at began
  split at began
  next eligible =>
    obtain rfl := Option.some.inj began
    obtain ⟨_, sameTerm, sameIndex, stillLeader, _, _, floor⟩ := ReadQuorum.checkFor_identity checked
    obtain ⟨campaign, active, electedHere⟩ := startView.leading eligible.1
    obtain ⟨_, currentCampaign, _⟩ := sampleView.leading stillLeader

    have atArrival := request.reached atInvocation
    have term := (atArrival.ballots_at_term leader campaign active).trans startView.term.symm
    change current.configuration = start.configuration at sameIndex
    have membership := confirm.read_voters_unchanged leader currentCampaign
      (startView.term.symm.trans (sameTerm.symm.trans sampleView.term))
      startView.index (sameIndex ▸ sampleView.index) startView.tip (startView.stable eligible.2.2.2.1)

    obtain ⟨entry, stored, barrierTerm⟩ := barrierEntry eligible.2.2.2.2.1
    have inside := Nat.le_trans eligible.2.2.2.2.2 startView.applied
    obtain ⟨record, logged, commitTerm⟩ := atArrival.barrier_commit_term leader (by omega) stored (barrierTerm.trans startView.term)
    have ready : ∃ record ∈ arrived.cluster.commits, record.term = campaign.term :=
      ⟨record, logged, commitTerm.trans (barrierTerm.trans term.symm)⟩

    have quorum := (Bool.and_eq_true_iff.mp checked).2
    rw [← membership] at quorum
    have covers := committedEntries_le (atArrival.fresh_read_floor leader active electedHere ready streams
      (term.symm ▸ contacts) quorum)
    have floorReached : (arrived.cluster.nodes leader).committed ≤ sample.applied leader := applied ▸ floor
    have positive := Nat.lt_of_lt_of_le eligible.2.2.2.2.1 (Nat.le_trans inside floorReached)
    exact ⟨positive, Nat.le_trans (request.committed_entries_grow atInvocation).length_le
      (Nat.le_trans covers floorReached)⟩
  next => simp at began

/-- Put a successful local check into the client history. The host
pairs replies to sends and samples the application at this cursor. -/
theorem checked_local_read {rules : Rules} {invoked arrived : Run} {sample : AppliedRun}
    (atInvocation : Reached rules invoked) (atSample : AppliedRun.Reached rules sample)
    (request : Continues rules invoked arrived) (confirm : Continues rules arrived sample.run)
    (leader : Peer) {start current : ReadQuorum.View} (startView : ReadView rules arrived leader start)
    (sampleView : ReadView rules sample.run leader current) (applied : current.applied = sample.applied leader)
    {expectedTerm : UInt64} {barrier counter : Nat} {fence : ReadQuorum.Fence}
    (barrierEntry : 0 < barrier → ∃ entry, (arrived.cluster.nodes leader).entries[barrier - 1]? = some entry ∧
      entry.term = start.term)
    (began : ReadQuorum.begin start expectedTerm barrier (arrived.cluster.nodes leader).committed counter = some fence)
    {streams : Peer → AppendFlights} {sent : Peer → Nat → Append → Prop}
    (checked : ReadQuorum.checkFor (rules.membership (sample.run.cluster.nodes leader)).configuration
      leader current fence streams = true)
    (contacts : ∀ peer, (streams peer).ContactsAfter fence.sentThrough (sent peer)
      (fun _ packet => FreshAppendTrace rules arrived sample.run leader peer fence.term packet))
    {last : Run} (afterReply : Continues rules sample.run last) (machine : Client.Machine α) (id : Nat) :

    -- Replay the entries through the local application cursor to recover the value the
    -- caller reads.
    let index := sample.applied leader
    let value := ((sample.run.cluster.nodes leader).entries.take index).foldl (rules.applyClient machine) machine.initial
    ReadInHistory rules machine last ⟨id, index, value⟩ := by
  obtain ⟨positive, covers⟩ := checked_read_floor atInvocation request confirm leader startView sampleView applied
    barrierEntry began checked contacts

  exact ReadInHistory.of_applied atInvocation atSample (request.trans confirm) afterReply leader rfl positive covers
    (applied ▸ sampleView.applied) rfl

end QuorumKit.Raft.History.Changing
