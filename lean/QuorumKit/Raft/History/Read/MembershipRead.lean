import QuorumKit.Raft.History.Read.ChangingReadQuorum
import QuorumKit.Raft.Native

/-!
# Can A report the final voter list yet?

A has applied the joint list at 2 and a read barrier at 3. The final
list at 4 is on disk. Read through 3. A snapshot there still names the
joint voters. See Ongaro's thesis, §4.3 and §6.4.

The host decodes each slot and keeps its cache in sync with the log.
The target of a pending change is local information on the leader.
Only the applied voters come from the committed prefix.
-/

namespace QuorumKit.Raft.History.MembershipLog

/-- A fresh round can use the last list on disk. The native guard
establishes the commit check in `Changing.ReadView`. A learner has
no slot in the log until the leader writes the joint entry. -/
theorem stable_voters {base : Membership} {log : List (Option Configuration)} {index committed : UInt64}
    (position : (recover base log).index = index.toNat)
    (stable : Native.configurationStable index committed
      (match (recover base log).configuration with | .joint .. => true | .stable _ => false) = true)
    {count : Nat} (covers : committed.toNat ≤ base.index + count) (fits : count ≤ log.length) :
    index.toNat ≤ committed.toNat ∧ recover base (log.take count) = recover base log ∧
      ∃ voters, (recover base log).configuration = .stable voters := by
  obtain ⟨single, inside⟩ := Bool.and_eq_true_iff.mp stable
  have known := UInt64.le_iff_toNat_le.mp (of_decide_eq_true inside)
  refine ⟨known, recover_take fits (by omega), ?_⟩

  cases kind : (recover base log).configuration with
  | stable voters => exact ⟨voters, rfl⟩
  | joint _ _ => simp [kind] at single

/-- Use the cache when the cursor covers its position. Otherwise
scan the applied suffix back to the image. Both offsets count from `base`. -/
def appliedVoters (base : Membership) (log : List (Option Configuration)) (image applied : Nat) : Membership :=
  let snapshot := snapshotAt base log image
  let suffix := log.drop image
  let cached := recover snapshot suffix
  if cached.index ≤ base.index + applied then cached else recover snapshot (suffix.take (applied - image))

/-- Only the index can move when a snapshot covers the last change. -/
theorem applied_voters (base : Membership) (log : List (Option Configuration)) {image applied : Nat}
    (before : image ≤ applied) (fits : applied ≤ log.length) :
    let logical := recover base (log.take applied)
    appliedVoters base log image applied = ⟨max (base.index + image) logical.index, logical.configuration⟩ := by
  let snapshot := snapshotAt base log image
  let suffix := log.drop image
  have scan : appliedVoters base log image applied = recover snapshot (suffix.take (applied - image)) := by
    unfold appliedVoters
    dsimp only
    split
    next covered =>
      have length : applied - image ≤ suffix.length := by
        simpa only [suffix, List.length_drop] using Nat.sub_le_sub_right fits image
      have cursor : snapshot.index + (applied - image) = base.index + applied := by
        simp only [snapshot, snapshotAt, Nat.add_assoc, Nat.add_sub_of_le before]
      exact (recover_take length (cursor.symm ▸ covered) (snapshot := snapshot)).symm
    next => rfl

  rw [scan]
  have inside : image ≤ (log.take applied).length := by simp [before, fits]
  have compacted := recover_compacted base (log.take applied) image inside
  simp only [List.take_take, Nat.min_eq_left before, List.drop_take] at compacted
  rw [show recover snapshot (suffix.take (applied - image)) = _ from compacted]
  dsimp only
  split
  next kept =>
    have unchanged := recover_take inside kept
    rw [List.take_take, Nat.min_eq_left before] at unchanged
    rw [Nat.max_eq_left kept, unchanged]
  next newer => rw [Nat.max_eq_right (Nat.le_of_not_ge newer)]

end QuorumKit.Raft.History.MembershipLog

namespace QuorumKit.Raft.History.Changing

/-- During a voter change the leader appends a fresh no-op. Once
applied, it gives the same floor as `checked_read_floor`. The host
pairs the ticket with that proposal on the same leader and term. -/
theorem AppliedRun.Reached.barrier_read_floor {rules : Rules} {invoked : Run} {sample : AppliedRun}
    (atInvocation : Changing.Reached rules invoked) (atSample : Reached rules sample)
    (path : Continues rules invoked sample.run) {barrier : Proposal}
    (fresh : barrier ∉ invoked.cluster.proposals) (submitted : barrier ∈ sample.run.cluster.proposals)
    (applied : barrier.prior.length < sample.applied barrier.leader)
    (known : sample.applied barrier.leader ≤ (sample.run.cluster.nodes barrier.leader).committed)
    {entry : Entry} (stored : (sample.run.cluster.nodes barrier.leader).entries[barrier.prior.length]? = some entry)
    (term : entry.term = barrier.entry.term) :
    0 < sample.applied barrier.leader ∧
      (committedEntries invoked.cluster.commits).length ≤ sample.applied barrier.leader := by
  refine ⟨by omega, committedEntries_le fun _ earlier => ?_⟩
  exact Nat.le_of_lt (atSample.completed_proposal_after_invocation atInvocation path fresh submitted applied
    (Nat.lt_of_lt_of_le applied known) stored term earlier)

/-- Read the voters at the apply cursor after either fence. A later
configuration on disk cannot change this answer. -/
theorem AppliedRun.Reached.membership_read {rules : Rules} {invoked : Run} {sample : AppliedRun}
    (atInvocation : Changing.Reached rules invoked) (atSample : Reached rules sample)
    (path : Continues rules invoked sample.run) (leader : Peer)
    (floor : 0 < sample.applied leader ∧ (committedEntries invoked.cluster.commits).length ≤ sample.applied leader)
    (known : sample.applied leader ≤ (sample.run.cluster.nodes leader).committed)
    {image : Nat} (before : image ≤ sample.applied leader) :
    let applied := sample.applied leader
    let log := rules.slots (sample.run.cluster.nodes leader)
    ∃ point, ReadPoint rules invoked point sample.run applied ∧
      let logical := rules.membership { entries := (committedEntries point.cluster.commits).take applied }
      MembershipLog.appliedVoters rules.base log image applied = ⟨max image logical.index, logical.configuration⟩ := by
  obtain ⟨point, within, same⟩ := atSample.read_prefix_after_floor atInvocation path leader floor.2 known
  refine ⟨point, within, ?_⟩

  have inside : sample.applied leader ≤ (rules.slots (sample.run.cluster.nodes leader)).length := by
    have length := atSample.applied_length leader known
    rw [List.length_take] at length
    simp only [Rules.slots, List.length_map]
    omega

  rw [MembershipLog.applied_voters _ _ before inside, ← same]
  simp only [Rules.membership, Rules.base, Rules.slots, List.map_take, Nat.zero_add]

end QuorumKit.Raft.History.Changing
