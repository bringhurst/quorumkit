import QuorumKit.ClusterHistory.Runtime.MembershipCampaign
import QuorumKit.Replica

/-!
# One pending configuration in a leader's log

A leader waits for its whole log to commit before writing a new
configuration. Once written, the entry may have data on either side.
A commit advances the boundary into that suffix. If it crosses the
configuration, the suffix has only data left. The next configuration
can be written only after the boundary reaches the end of the log.

These steps follow one leader beginning with a known committed prefix.
The host identifies commit advances and encodes the log slots. The
model does not decide which prefix a new leader can start with.
-/

namespace QuorumKit.ClusterHistory.MembershipLog

/-- The commit boundary counts slots after the snapshot. -/
inductive LeaderLog (snapshot : Membership) : List (Option Configuration) → Nat → Prop where
  | start (log) : LeaderLog snapshot log log.length
  | data {log committed} : LeaderLog snapshot log committed → LeaderLog snapshot (log ++ [none]) committed
  | configuration {log committed leader next limit change nextVoters} : LeaderLog snapshot log committed →
      activeMembership leader = some (recover snapshot log) →
      leader.hard.lastLogIndex.toNat = snapshot.index + log.length → committed = log.length →
      appendMembership leader leader.hard.lastLogIndex limit change = some next →
      activeMembership next = some (⟨snapshot.index + log.length + 1, nextVoters⟩ : Membership) →
      LeaderLog snapshot (log ++ [some nextVoters]) committed
  | commit {log committed through} : LeaderLog snapshot log committed → committed ≤ through →
      through ≤ log.length → LeaderLog snapshot log through

/-- After the commit boundary there may be one configuration. Record its
plan at the index where the leader appended it. -/
inductive Pending (snapshot : Membership) (shared : List (Option Configuration)) : List (Option Configuration) → Prop where
  | data (count : Nat) : Pending snapshot shared (List.replicate count none)
  | planned (plan : PlannedSuffix snapshot shared) : Pending snapshot shared
      (List.replicate plan.before none ++ [some plan.next.configuration] ++ List.replicate plan.after none)

private theorem recover_data (snapshot : Membership) (log : List (Option Configuration)) (count : Nat) :
    recover snapshot (log ++ List.replicate count none) = recover snapshot log := by
  have kept : (recover snapshot log).index ≤ snapshot.index + log.length := by
    unfold recover
    cases found : latest snapshot.index log with
    | none => simp
    | some voters => simpa using (latest_index found).2
  simpa using recover_without_scan (written := List.replicate count none) (Nat.le_refl _) kept (by simp)

private theorem Pending.appendData {snapshot shared tail} (pending : Pending snapshot shared tail) :
    Pending snapshot shared (tail ++ [none]) := by
  cases pending with
  | data count =>
    rw [← List.replicate_succ']
    exact .data _
  | planned plan =>
    rw [List.append_assoc, ← List.replicate_succ']
    exact .planned ({ plan with after := plan.after + 1 })

private theorem Pending.advance {snapshot shared tail} (pending : Pending snapshot shared tail) (count : Nat) :
    Pending snapshot (shared ++ tail.take count) (tail.drop count) := by
  cases pending with
  | data countData =>
    rw [List.drop_replicate]
    exact .data _
  | planned plan =>
    by_cases before : count ≤ plan.before
    · have cut : count ≤ (List.replicate plan.before (none : Option Configuration)).length := by simpa using before
      rw [List.append_assoc, List.take_append_of_le_length cut, List.take_replicate, Nat.min_eq_left before,
        List.drop_append_of_le_length cut, List.drop_replicate, ← List.append_assoc]
      refine .planned {
        before := plan.before - count
        after := plan.after
        committed := plan.committed
        change := plan.change
        next := plan.next
        planned := ?_
      }
      rw [recover_data, List.length_append, List.length_replicate]
      rw [show snapshot.index + (shared.length + count) + (plan.before - count) + 1 =
        snapshot.index + shared.length + plan.before + 1 by omega]
      exact plan.planned
    · have through : (List.replicate plan.before (none : Option Configuration) ++ [some plan.next.configuration]).length ≤ count := by
        simp
        omega
      rw [List.drop_append, List.drop_of_length_le through, List.nil_append, List.drop_replicate]
      exact .data _

/-- The suffix above a leader's commit boundary consists of data and at
most one legal configuration update from the committed prefix. -/
theorem LeaderLog.pending {snapshot log committed} (reached : LeaderLog snapshot log committed) :
    ∃ shared tail, log = shared ++ tail ∧ shared.length = committed ∧ Pending snapshot shared tail := by
  induction reached with
  | start log => exact ⟨log, [], by simp, rfl, .data 0⟩
  | @data log committed _ ih =>
    obtain ⟨shared, tail, splitLog, length, pending⟩ := ih
    exact ⟨shared, tail ++ [none], by simp [splitLog, List.append_assoc], length, pending.appendData⟩
  | @configuration log committed leader next limit change voters _ active tip drained appended nextActive _ =>
    obtain ⟨current, updated, currentActive, updatedActive, index, planned⟩ :=
      appendMembership_has_plan leader next leader.hard.lastLogIndex limit change appended
    rw [active] at currentActive
    rw [nextActive] at updatedActive
    cases Option.some.inj currentActive
    cases Option.some.inj updatedActive
    rw [tip] at planned
    let plan : PlannedSuffix snapshot log := ⟨0, 0, snapshot.index + log.length, change, _, by simpa using planned⟩
    exact ⟨log, [some voters], rfl, drained.symm, by simpa [plan] using Pending.planned plan⟩
  | @commit log committed through _ forward fits ih =>
    obtain ⟨shared, tail, splitLog, length, pending⟩ := ih
    have available : through - committed ≤ tail.length := by
      rw [splitLog, List.length_append, length] at fits
      omega
    refine ⟨shared ++ tail.take (through - committed), tail.drop (through - committed), ?_, ?_,
      pending.advance (through - committed)⟩
    · rw [List.append_assoc, List.take_append_drop, splitLog]
    · rw [List.length_append, List.length_take, Nat.min_eq_left available, length]
      omega

/-- A follower can recover any cut after the committed prefix. Its
campaign still needs a majority of the prefix's transition side. -/
theorem LeaderLog.recovered_has_side {snapshot log committed} (reached : LeaderLog snapshot log committed)
    (keep : Nat) : (recover snapshot (log.take (committed + keep))).configuration.HasSide
      (recover snapshot (log.take committed)).configuration.transitionSide := by
  obtain ⟨shared, tail, rfl, rfl, pending⟩ := reached.pending
  rw [List.take_append_of_le_length (Nat.le_refl shared.length), List.take_length,
    List.take_append, Nat.add_sub_cancel_left, List.take_of_length_le (Nat.le_add_right _ _)]
  cases pending with
  | data count =>
    rw [List.take_replicate, recover_data]
    exact Configuration.has_transition_side _
  | planned plan => exact plan.recovered_has_side keep

/-- Two leaders' logs may end with different plans. When their committed
prefixes select the same voters, any two cuts above those prefixes need
one common voter. This is a quorum comparison, not a reachability claim
about the two leaders or their commit boundaries. -/
theorem LeaderLog.recovered_quorums_intersect {a b logA logB committedA committedB}
    (first : LeaderLog a logA committedA) (second : LeaderLog b logB committedB)
    (shared : (recover a (logA.take committedA)).configuration = (recover b (logB.take committedB)).configuration)
    (keepA keepB : Nat) (votesA votesB : UInt64 → Bool)
    (quorumA : hasQuorum (recover a (logA.take (committedA + keepA))).configuration votesA = true)
    (quorumB : hasQuorum (recover b (logB.take (committedB + keepB))).configuration votesB = true) :
    ∃ voter, votesA voter = true ∧ votesB voter = true := by
  have sideB := second.recovered_has_side keepB
  rw [← shared] at sideB
  obtain ⟨voter, _, both⟩ := quorums_intersect_on _ _ _ votesA votesB
    (first.recovered_has_side keepA) sideB quorumA quorumB
  exact ⟨voter, both⟩

/-- A commit advance uses the leader's latest configuration. A campaign
that recovered another cut above the same committed configuration must
include a voter that matched the advance. This compares a match and a
vote. The host still has to trace each to the corresponding RPC. -/
theorem LeaderLog.commit_intersects_recovered_election {a b logA logB committedA committedB}
    (leaderLog : LeaderLog a logA committedA) (campaignLog : LeaderLog b logB committedB)
    (shared : (recover a (logA.take committedA)).configuration = (recover b (logB.take committedB)).configuration)
    (leader : ReplicaState) (active : activeMembership leader = some (recover a logA))
    (matchIndex : UInt64 → Nat) (entries : List (Nat × UInt64))
    (advanced : a.index + committedA < commitAsLeader leader matchIndex (a.index + committedA) entries)
    (keep : Nat) (campaign : Campaign)
    (won : elected (recover b (logB.take (committedB + keep))).configuration campaign = true) :
    ∃ voter, commitAsLeader leader matchIndex (a.index + committedA) entries ≤ matchIndex voter ∧
      campaign.votes.contains voter = true := by
  have commitSide := leaderLog.recovered_has_side logA.length
  rw [List.take_of_length_le (by omega)] at commitSide
  have electionSide := campaignLog.recovered_has_side keep
  rw [← shared] at electionSide
  obtain ⟨voter, _, matched, counted⟩ := commitAsLeader_intersects_election leader _ active matchIndex
    (a.index + committedA) entries advanced _ campaign _ commitSide electionSide won
  exact ⟨voter, matched, counted⟩

end QuorumKit.ClusterHistory.MembershipLog
