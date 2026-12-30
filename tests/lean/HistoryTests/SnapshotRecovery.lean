import QuorumKit.Raft.History

namespace QuorumKit.Raft.History.Examples

private def oldSnapshotLog : SnapshotRecovery.Disk :=
  ⟨3, [{ term := 1, command := 41 }, { term := 1, command := 51 }, { term := 1, command := 61 }]⟩

example : oldSnapshotLog.recoverSuffix 5 2 false = none := by decide
example : ({ oldSnapshotLog with entries := oldSnapshotLog.entries.take 2 }).recoverSuffix 5 2 true =
    some [] := by decide
example : ({ oldSnapshotLog with entries := oldSnapshotLog.entries.take 1 }).recoverSuffix 5 2 true =
    some [] := by decide
example : (⟨5, []⟩ : SnapshotRecovery.Disk).recoverSuffix 5 2 true = some [] := by decide

/-- The image matches the last entry. A crash can still leave only the
first record of the old suffix before the first index moves. -/
example : ({ oldSnapshotLog with entries := oldSnapshotLog.entries.take 1 }).recoverSuffix 6 1 true = some [] := by
  let state : ReplicaState := { hard := ⟨2, some 1, 1, 6⟩, role := .follower }
  have planned : installSnapshot state 5 6 1 (oldSnapshotLog.termAt 6) = some (state, false) := rfl
  have published := SnapshotRecovery.Published.install_cut (disk := oldSnapshotLog) rfl planned 1
  exact published.recover_native_install (keep := false) (state := state) (committed := 5) rfl rfl (by decide)

/-- An image below the last local entry can keep the suffix. A crash
before the first index moves must reopen with those same records. -/
example : oldSnapshotLog.recoverSuffix 5 1 true = some [{ term := 1, command := 61 }] := by
  let state : ReplicaState := { hard := ⟨2, some 1, 1, 6⟩, role := .follower }
  exact SnapshotRecovery.Published.recover_native_install (keep := true) (state := state)
    (disk := oldSnapshotLog) (index := 5) (committed := 4) (term := 1) rfl rfl (by decide) .unchanged

/-- With the marker still at 4, a matching image through 5 leaves entry
6 visible. Reopen twice. The second pass cannot drop that entry. -/
example :
    let tail : List Entry := [⟨1, 61⟩]
    SnapshotRecovery.Published oldSnapshotLog 5 1 ⟨5, tail⟩ ∧
      (⟨5, tail⟩ : SnapshotRecovery.Disk).recoverSuffix 5 1 true = some tail := by
  exact SnapshotRecovery.Published.finish_cut (after := oldSnapshotLog) .unchanged (by decide) rfl

/-- The first append after reopen can replace the unmatched suffix.
Its keep count in the expanded log includes the image entries. -/
example {after : SnapshotRecovery.Disk} (crashed : SnapshotRecovery.Published oldSnapshotLog 5 1 after) :
    let request : AppendRequest Entry := ⟨5, 1, [⟨2, 62⟩], 6⟩
    ∃ suffix, after.recoverSuffix 5 1 true = some suffix ∧
      (planAppend Entry.term ⟨5, 1, suffix, 5⟩ request).map (fun edit =>
        { edit with log := { edit.log with keep := 5 + edit.log.keep } }) = some ⟨⟨5, 0⟩, 6⟩ := by
  let image : List Entry := [⟨1, 11⟩, ⟨1, 21⟩, ⟨1, 31⟩, ⟨1, 41⟩, ⟨1, 51⟩]
  obtain ⟨suffix, recovered, plan⟩ := crashed.plan_after_reopen (by decide) (image := image)
    rfl rfl 5 ⟨5, 1, [⟨2, 62⟩], 6⟩ (by decide)
  have same := Option.some.inj (recovered.symm.trans (crashed.recover (by decide)))
  subst suffix
  exact ⟨_, recovered, plan.trans rfl⟩

/-- An interrupted append after reopen preserves the commit above the
image even when no replacement entries reach disk. -/
example :
    let image : List Entry := [⟨1, 11⟩, ⟨1, 21⟩, ⟨1, 31⟩, ⟨1, 41⟩, ⟨1, 51⟩]
    (image ++ ([⟨1, 61⟩, ⟨1, 71⟩] : List Entry)).take 6 <+: image ++ [⟨1, 61⟩] := by
  let before : SnapshotRecovery.Disk := ⟨3, oldSnapshotLog.entries ++ [⟨1, 71⟩]⟩
  let image : List Entry := [⟨1, 11⟩, ⟨1, 21⟩, ⟨1, 31⟩, ⟨1, 41⟩, ⟨1, 51⟩]
  let suffix : List Entry := [⟨1, 61⟩, ⟨1, 71⟩]
  let request : AppendRequest Entry := ⟨5, 1, [⟨1, 61⟩, ⟨2, 72⟩], 7⟩
  let edit : AppendEdit := ⟨⟨1, 1⟩, 7⟩
  have published : SnapshotRecovery.Published before 5 1 ⟨5, suffix⟩ := .compacted
  exact (published.append_cut_after_reopen (by decide) (image := image) rfl rfl (suffix := suffix) rfl
    (request := request) (edit := edit) (committed := 6) (by decide) rfl 0).2

private def jointImage : Membership := ⟨5, .joint [1, 2, 3] [4, 5, 6]⟩

private def decodeSnapshotVoters (entry : Entry) : Option Configuration :=
  match entry.command with
  | 51 => some jointImage.configuration
  | 61 => some (.stable [4, 5, 6])
  | _ => none

/-- Publication interrupted before removing the old records. A mismatched
boundary discards the final voter list even when all its bytes survived. -/
example : oldSnapshotLog.recoverVoters decodeSnapshotVoters jointImage 2 true = some jointImage :=
  SnapshotRecovery.Published.recover_image_voters (.unchanged (disk := oldSnapshotLog))
    (by decide) (by decide) _

/-- A matching image keeps the final configuration above its joint
prefix. The fallback moved to the snapshot without changing the voters. -/
example : (oldSnapshotLog.recoverVoters decodeSnapshotVoters jointImage 1 true).map Membership.configuration =
    some (.stable [4, 5, 6]) := by
  exact SnapshotRecovery.Published.recover_matching_voters (.unchanged (disk := oldSnapshotLog))
    (by decide) rfl decodeSnapshotVoters (.stable [1, 2, 3]) rfl

/-- Reopening keeps a pending final entry even after the first index
has moved past the joint entry. -/
example (after : SnapshotRecovery.Disk)
    (crashed : SnapshotRecovery.Published oldSnapshotLog jointImage.index 1 after) :
    ∃ entries, after.recoverSuffix jointImage.index 1 true = some entries ∧
      MembershipLog.LeaderLog jointImage (entries.map decodeSnapshotVoters) 0 := by
  let old := Configuration.stable [1, 2, 3]
  let base : Membership := ⟨3, old⟩
  let leader : ReplicaState :=
    { hard := ⟨1, some 1, 1, 5⟩, role := .leader old ⟨1, 1, [1, 2]⟩ rfl, leaderMembership := some jointImage }
  have before : MembershipLog.LeaderLog base [none, some jointImage.configuration] 2 := .start _
  have written : MembershipLog.LeaderLog base (oldSnapshotLog.entries.map decodeSnapshotVoters) 2 :=
    .configuration (leader := leader) (limit := maxTerm) (change := .finish) before rfl rfl rfl rfl rfl
  exact crashed.recover_matching_membership_log (by decide) rfl decodeSnapshotVoters old written (by decide) rfl

/-- The append conflicts with the last local entry above a snapshot.
Even if none of the replacement is written, the cut keeps the entry
already committed after the snapshot. -/
example : (planAppend id
    ({ baseIndex := 4, baseTerm := 2, committed := 5, entries := [2, 3] } : LogView UInt64)
    { prevIndex := 4, prevTerm := 2, entries := [2, 4], leaderCommit := 6 }).map
    (fun edit => ([2, 3].take edit.log.keep, edit.log.skip)) = some ([2], 1) := by decide

-- An empty request can match the checkpoint itself below the latest entry.
example :
    let log : LogView UInt64 := { baseIndex := 4, baseTerm := 2, committed := 5, entries := [2, 3] }
    termAt id log 4 = some 2 := by
  intro log
  exact appendLog_covers_end_term id (log := log)
    (request := { prevIndex := 4, prevTerm := 2, entries := [], leaderCommit := 4 }) rfl

private def followerAtSeven : ReplicaState := Native.create 3 true 2 3 7

/-- Window after index six. The follower replaces entry seven and adds
entry eight. The term write clears its old vote. The commit notice can
advance only through the end of this batch. -/
example :
    let result := Native.append followerAtSeven 4 2 6 6 2 6 9 #[3] #[4, 4]
    let next := Native.appendState result
    (next.hard.term, next.hard.votedFor, next.hard.lastLogIndex, Native.appendAccepted result,
      Native.appendKeep result, Native.appendSkip result, Native.appendCommitted result) =
      (4, none, 8, true, 0, 0, 8) := by decide

/-- The previous index falls before the snapshot. Even with no prefix
omitted, the request changes the term and leaves the log tip alone. -/
example :
    let result := Native.append followerAtSeven 4 2 4 6 1 3 9 #[2, 2, 3] #[4, 4]
    let next := Native.appendState result
    (next.hard.term, next.hard.votedFor, next.hard.lastLogIndex, Native.appendAccepted result) =
      (4, none, 7, false) := by decide

private def flightPacket (prior command : Nat) : Append :=
  { sender := 1, recipient := 2, term := 3,
    request := { prevIndex := prior, prevTerm := 3, entries := [⟨3, command⟩], leaderCommit := 0 } }

private def flightStream : AppendFlights := { leader := 1, follower := 2, term := 3 }

/-- The second batch can reply first. A later success still names only
its own batch. Neither score goes back to that batch's index or ticket. -/
example :
    let (pending, first) := flightStream.issue (flightPacket 7 71)
    let (pending, second) := pending.issue (flightPacket 8 81)
    let (confirmed, newer) := pending.complete second (some 3)
    let (after, older) := confirmed.complete first (some 3)
    (newer.map Append.through, older.map Append.through, after.matched, after.lastAck) = (some 9, some 8, 9, 2) := by decide

/-- The caller samples the shared counter between two sends of the same
packet. A reply to the older send can advance the match without counting
as a contact for the read. -/
example :
    let packet := flightPacket 7 71
    let first := flightStream.issueAt 3 packet (by decide)
    let fence := 5
    let second := first.1.issueAt 7 packet (by
      change 3 < 7
      decide)
    let (before, _) := second.1.complete first.2 (some 3)
    let (after, _) := before.complete second.2 (some 3)
    (before.matched, decide (fence < before.lastAck), after.matched, decide (fence < after.lastAck)) =
      (8, false, 8, true) := by decide

/-- A rejection after the newer success keeps its scores. Replaying a
completion for the consumed ticket does not score another request. -/
example :
    let (pending, first) := flightStream.issue (flightPacket 7 71)
    let (pending, second) := pending.issue (flightPacket 8 81)
    let (confirmed, _) := pending.complete second (some 3)
    let (after, _) := confirmed.complete first none
    (after.matched, after.lastAck, (after.complete first (some 3)).2.isNone) = (9, 2, true) := by decide

/-- Reopen in the same term and reuse the number for a different packet.
The first driver's completion must not consume the new request. -/
example :
    let (pending, old) := flightStream.issue (flightPacket 7 71)
    let (reopened, current) := (pending.reset 3).issue (flightPacket 8 81)
    let (ignored, stale) := reopened.complete old (some 3)
    let (done, accepted) := ignored.complete current (some 3)
    (old.number, current.number, stale.isNone, accepted.map Append.through, done.matched) = (1, 1, true, some 9, 9) := by decide

private def readingLeader : ReadQuorum.View :=
  { origin := 17, term := 3, configuration := 4, leader := true, transferring := false,
    changingVoters := false, applied := 7 }

/-- Keep the applied floor at seven. The send above the starting counter
confirms the read. Its reply cannot confirm the same fence after reopen
or a change in term or configuration. -/
example :
    let fence := (ReadQuorum.begin readingLeader 3 2 7 5).getD ⟨0, 0, 0, 0, 0⟩
    let streams (ack : Nat) (peer : Peer) := { flightStream with lastAck := if peer == 2 then ack else 0 }
    let check := fun view ack => ReadQuorum.check [1, 2, 3] 1 view fence (streams ack)
    (check readingLeader 5, check readingLeader 7,
      check { readingLeader with applied := 6 } 7, check { readingLeader with origin := 18 } 7,
      check { readingLeader with term := 4 } 7, check { readingLeader with configuration := 8 } 7,
      check { readingLeader with transferring := true } 7) = (false, true, false, false, false, false, false) := by decide

end QuorumKit.Raft.History.Examples
