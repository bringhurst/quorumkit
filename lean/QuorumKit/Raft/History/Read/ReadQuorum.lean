import QuorumKit.Raft.History.Read.ReadIndex
import QuorumKit.Raft.History.Read.ReadFlightScores

/-!
# Checking a read fence

The driver samples its request counter before it queues new appends.
The fence belongs to one driver, term, and configuration. The same
serialized worker checks it and samples the application. These checks
model `BeginReadQuorum` and `CheckReadQuorum` for fixed voters.

The projection relates the worker's leadership, applied index, barrier,
and append scores to the cluster history. Pairing a transport completion
with its original send remains a host obligation.
-/

namespace QuorumKit.Raft.History.ReadQuorum

structure View where
  origin : Nat
  term : UInt64
  configuration : Nat
  leader : Bool
  transferring : Bool
  changingVoters : Bool
  applied : Nat

structure Fence where
  origin : Nat
  term : UInt64
  configuration : Nat
  commit : Nat
  sentThrough : Nat

/-- `sentThrough` is the last request number before queuing fresh appends.
The caller returns this fence only if it can queue those appends. -/
def begin (view : View) (expectedTerm : UInt64) (barrier commit sentThrough : Nat) : Option Fence :=
  -- A term change or leadership transfer can invalidate a read while the caller waits for
  -- replies.
  if view.leader = true ∧ view.term = expectedTerm ∧ view.transferring = false ∧ view.changingVoters = false ∧
      0 < barrier ∧ barrier ≤ view.applied then
    some ⟨view.origin, view.term, view.configuration, commit, sentThrough⟩
  else
    none

/-- The worker itself counts as a contact. A peer's match index is not a
contact score. A response from the wrong driver cannot confirm the read. -/
def checkFor (voters : Configuration) (leader : Peer) (view : View) (fence : Fence) (streams : Peer → AppendFlights) : Bool :=
  decide (view.origin = fence.origin ∧ view.term = fence.term ∧ view.configuration = fence.configuration ∧
    view.leader = true ∧ view.transferring = false ∧ view.changingVoters = false ∧ fence.commit ≤ view.applied) &&
  hasQuorum voters (fun peer => decide (peer = leader ∨ fence.sentThrough < (streams peer).lastAck))

def check (voters : List Peer) (leader : Peer) (view : View) (fence : Fence) (streams : Peer → AppendFlights) : Bool :=
  checkFor (.stable voters) leader view fence streams

/-- A successful round can only be checked by the same driver, term, and
configuration. Stepping down or starting a transfer invalidates the check. -/
theorem checkFor_identity {voters leader view fence streams} (ready : checkFor voters leader view fence streams = true) :
    view.origin = fence.origin ∧ view.term = fence.term ∧ view.configuration = fence.configuration ∧
    view.leader = true ∧ view.transferring = false ∧ view.changingVoters = false ∧ fence.commit ≤ view.applied :=
  of_decide_eq_true (Bool.and_eq_true_iff.mp ready).1

theorem check_identity {voters leader view fence streams} (ready : check voters leader view fence streams = true) :
    view.origin = fence.origin ∧ view.term = fence.term ∧ view.configuration = fence.configuration ∧
    view.leader = true ∧ view.transferring = false ∧ view.changingVoters = false ∧ fence.commit ≤ view.applied :=
  checkFor_identity ready

/-- The worker reports leadership only for the current winning campaign.
The barrier is a position in that term and is applied before reads begin.
A host must connect these facts to its role and apply transitions. -/
structure AtStart (voters : List Peer) (arrived : Cluster) (leader : Peer) (view : View) (barrier : Nat) : Prop where
  term : view.term = (arrived.nodes leader).hard.term
  leading : view.leader = true → ∃ campaign, (arrived.nodes leader).campaign = some campaign ∧
    elected (.stable voters) campaign = true
  appliedThrough : view.applied ≤ (arrived.nodes leader).committed
  barrierEntry : 0 < barrier → ∃ entry, (arrived.nodes leader).entries[barrier - 1]? = some entry ∧
    entry.term = view.term

private theorem committed_barrier {voters arrived checked leader view barrier}
    (reached : StorageReached voters arrived) (project : AtStart voters arrived leader view barrier)
    (positive : 0 < barrier) (applied : barrier ≤ view.applied)
    (heard : Peer → Bool) (quorum : hasQuorum (.stable voters) heard = true)
    (fresh : ∀ voter, heard voter = true → voter = leader ∨
      FreshAppendContact voters arrived checked leader voter view.term) :
    ∃ record ∈ arrived.commits, record.term = view.term := by
  let commit := (arrived.nodes leader).committed
  have within : barrier ≤ commit := Nat.le_trans applied project.appliedThrough
  have older := reached.fresh_contacts_exclude_prior_winner project.term.symm heard quorum fresh
  obtain ⟨record, stored, fits, common⟩ := reached.node_commit_has_prefix leader (Nat.lt_of_lt_of_le positive within)
  obtain ⟨entry, present, term⟩ := project.barrierEntry positive
  have same := congrArg (fun entries : List Entry => entries[barrier - 1]?) (List.prefix_iff_eq_take.mp common)
  rw [List.length_take_of_le fits, List.getElem?_take_of_lt (by omega),
    List.getElem?_take_of_lt (by omega), present] at same
  obtain ⟨before, earlier, path, cert⟩ := reached.committed_prefix_has_quorum record stored
  obtain ⟨campaign, active, won⟩ := cert.election
  have winner := earlier.active_campaign_identity record.leader campaign active
  have upper : record.term ≤ view.term := (winner.2.1.trans cert.term) ▸ older campaign (path.winner_stays_in_history (winner.2.2 won))
  have included := List.mem_of_getElem? same
  rw [cert.chosen] at included
  have lower := (earlier.disk_terms record.leader).past entry ((List.take_prefix _ _).subset included)
  exact ⟨record, stored, UInt64.le_antisymm upper (term ▸ cert.term ▸ lower)⟩

/-- Project a successful driver check to a fresh quorum round. This keeps
its starting commit index, even if later appends have raised commit. -/
theorem checked_round {voters arrived checked leader start current expectedTerm barrier counter fence streams}
    {sent : Peer → Nat → Append → Prop} (reached : StorageReached voters arrived) (project : AtStart voters arrived leader start barrier)
    (began : begin start expectedTerm barrier (arrived.nodes leader).committed counter = some fence)
    (ready : check voters leader current fence streams = true)
    (contacts : ∀ peer, (streams peer).ContactsAfter fence.sentThrough (sent peer)
      (fun _ packet => FreshAppendTrace voters arrived checked leader peer fence.term packet)) :
    fence.commit = (arrived.nodes leader).committed ∧ FreshReadRound voters arrived checked leader := by
  unfold begin at began
  split at began
  next eligible =>
    obtain rfl := Option.some.inj began

    -- Connect the driver's view of leadership to the winning campaign in the model. That
    -- gives us a ballot to compare with any later win.
    obtain ⟨campaign, active, won⟩ := project.leading eligible.1
    have term := ((reached.active_campaign_identity leader campaign active).2.1).trans project.term.symm
    have quorum := (Bool.and_eq_true_iff.mp ready).2
    obtain ⟨heard, enough, fresh⟩ := append_scores_confirm_read streams contacts quorum
    obtain ⟨record, stored, committed⟩ := committed_barrier reached project eligible.2.2.2.2.1 eligible.2.2.2.2.2
      heard enough fresh
    exact ⟨rfl, campaign, heard, active, won, ⟨record, stored, committed.trans term.symm⟩, enough, term ▸ fresh⟩
  next => simp at began

/-- Check and sample on the same worker. The reported value is the
application state at a point in the original caller's interval. -/
theorem checked_local_read {voters invocation arrived leader start current expectedTerm barrier counter fence streams}
    {sample : Application} {sent : Peer → Nat → Append → Prop} (atInvocation : StorageReached voters invocation)
    (request : StorageContinues voters invocation arrived) (confirm : StorageContinues voters arrived sample.cluster)
    (atSample : Application.Reached voters sample) (project : AtStart voters arrived leader start barrier)
    (began : begin start expectedTerm barrier (arrived.nodes leader).committed counter = some fence)
    (ready : check voters leader current fence streams = true) (applied : current.applied = sample.applied leader)
    (contacts : ∀ peer, (streams peer).ContactsAfter fence.sentThrough (sent peer)
      (fun _ packet => FreshAppendTrace voters arrived sample.cluster leader peer fence.term packet))
    (initial : α) (run : α → Entry → α) :
    ∃ point, ReadPoint voters invocation point sample.cluster (sample.applied leader) ∧
      sample.machineState leader initial run =
        ((committedEntries point.commits).take (sample.applied leader)).foldl run initial := by
  obtain ⟨index, round⟩ := checked_round (request.reached atInvocation) project began ready contacts
  have floor := (check_identity ready).2.2.2.2.2.2
  exact round.read_point_from_invocation atInvocation atSample request confirm .here leader
    (index ▸ applied ▸ floor) initial run

end QuorumKit.Raft.History.ReadQuorum
