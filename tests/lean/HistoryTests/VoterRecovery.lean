import HistoryTests.FixedVoters

namespace QuorumKit.Raft.History.Examples

private def initialMembership : Membership := ⟨0, .stable [1, 2, 3]⟩

private def changeLog : List (Option Configuration) :=
  [none, some (.joint [1, 2, 3] [2, 3, 4]), none, some (.stable [2, 3, 4])]

/-- At slot three A can read the joint list. A snapshot there moves its
index to three. The final list at four still needs to commit. -/
example : MembershipLog.appliedVoters initialMembership changeLog 0 3 = ⟨2, .joint [1, 2, 3] [2, 3, 4]⟩ := rfl
example : MembershipLog.appliedVoters initialMembership changeLog 3 3 = ⟨3, .joint [1, 2, 3] [2, 3, 4]⟩ := rfl
example : MembershipLog.appliedVoters initialMembership changeLog 3 4 = ⟨4, .stable [2, 3, 4]⟩ := rfl

/-- C is down. The first joint change adds D. The second removes C.
Only the final list can afford to lose B as well. -/
example : Native.canLose #[1, 2, 3, 4] #[1, 2, 3] #[1, 2, 4] 0 = true := by decide
example : Native.canLose #[1, 2, 4] #[1, 2, 3, 4] #[1, 2, 4] 1 = false := by decide
example : Native.canLose #[1, 2, 4] #[] #[1, 2, 4] 1 = true := by decide

/-- A uses the voters from its election. A snapshot moves their index
from zero to five. A delayed approval from before the snapshot fails. -/
private def electedAtFive : ReplicaState :=
  { hard := ⟨8, some 1, 8, 5⟩, role := .leader (.stable [1, 2, 3]) ⟨1, 8, [1, 2]⟩ rfl }

example : Native.checkChange electedAtFive 5 5 false 8 0 #[1, 2, 3] = 0 := by decide
example : Native.checkChange electedAtFive 5 5 true 8 5 #[1, 2, 3] = 1 := by decide
example : Native.checkChange electedAtFive 5 5 false 8 5 #[3, 2, 1] = 2 := by decide

/-- Losing contact with B and C cancels leadership without moving the term. -/
example : Native.checkChange (checkLeaderQuorum electedAtFive [1]) 5 5 false 8 5 #[1, 2, 3] = 0 := by decide

/-- A crash before the final record reaches disk reopens with both voter
lists, even if the leader had already sent the final configuration. -/
example : MembershipLog.recover initialMembership (changeLog.take 3) = ⟨2, .joint [1, 2, 3] [2, 3, 4]⟩ := rfl

/-- Compact the joint entry into an image. A surviving final entry still
wins the scan at its original index. -/
example :
    let boundary := MembershipLog.recover initialMembership (changeLog.take 3)
    MembershipLog.recover ⟨3, boundary.configuration⟩ (changeLog.drop 3) = ⟨4, .stable [2, 3, 4]⟩ := rfl

/-- The stable sets share no voters. Both disks select the joint list
through index three. Only one can recover the final configuration. -/
example :
    let joint := Configuration.joint [1, 2, 3] [4, 5, 6]
    let decode := fun (entry : Entry) =>
      if entry.command == 1 then some joint
      else if entry.command == 2 then some (.stable [4, 5, 6]) else none
    let log : List Entry := [⟨1, 0⟩, ⟨1, 1⟩, ⟨2, 0⟩, ⟨2, 2⟩]
    let truncated := log.take 3
    (MembershipLog.through decode initialMembership log 3,
      MembershipLog.through decode initialMembership truncated 3,
      MembershipLog.through decode initialMembership log 4) =
      (⟨2, joint⟩, ⟨2, joint⟩, ⟨4, .stable [4, 5, 6]⟩) := rfl

/-- The first disk has data after the joint entry. The second disk also
has the final entry. The joint campaign needs a vote from the same new
side as the final campaign. The two stable lists are disjoint. -/
example :
    let joint := Configuration.joint [1, 2, 3] [4, 5, 6]
    let final := Configuration.stable [4, 5, 6]
    let shared : List (Option Configuration) := [none, some joint]
    let suffix : List (Option Configuration) := [none, some final, none]
    (MembershipLog.recover initialMembership (shared ++ suffix.take 1)).configuration = joint ∧
      (MembershipLog.recover initialMembership (shared ++ suffix.take 3)).configuration = final ∧
      ∃ voter : UInt64, [1, 2, 4, 5].contains voter = true ∧ [5, 6].contains voter = true := by
  dsimp only
  refine ⟨rfl, rfl, ?_⟩
  exact MembershipLog.one_entry_cut_quorums_intersect initialMembership
    [none, some (.joint [1, 2, 3] [4, 5, 6])] 1 1 2 1 3 .finish ⟨4, .stable [4, 5, 6]⟩
    rfl [1, 2, 4, 5].contains [5, 6].contains rfl rfl

/-- The old majority is the only side in common. The two uncommitted
plans name different voters and occupy different indexes. -/
example :
    ∃ voter : UInt64, [1, 2, 4, 5].contains voter = true ∧ [2, 3, 7, 8].contains voter = true := by
  let first : MembershipLog.PlannedSuffix initialMembership [] :=
    ⟨0, 1, 0, .start [4, 5, 6], ⟨1, .joint [1, 2, 3] [4, 5, 6]⟩, rfl⟩
  let second : MembershipLog.PlannedSuffix initialMembership [] :=
    ⟨1, 0, 0, .start [7, 8, 9], ⟨2, .joint [1, 2, 3] [7, 8, 9]⟩, rfl⟩
  exact MembershipLog.competing_plan_quorums_intersect first second 1 2
    [1, 2, 4, 5].contains [2, 3, 7, 8].contains rfl rfl

/-- A leader from the old side has committed the joint entry. It stops
when the final append returns an error, even if the record survived. -/
private def finalWrite (result : MembershipLog.MembershipWrite) : Option (Bool × Membership) := do
  let joint := Configuration.joint [1, 2, 3] [4, 5, 6]
  let campaign : Campaign := ⟨1, 3, [1, 2, 4, 5]⟩
  let leader : ReplicaState :=
    { hard := ⟨3, some 1, 3, 2⟩, role := .leader joint campaign rfl, leaderMembership := some ⟨2, joint⟩ }
  let output ← MembershipLog.writeMembership leader [none, some joint] 2 maxTerm .finish result
  some (output.live.isSome, MembershipLog.recover initialMembership output.slots)

example : finalWrite (.failed false) = some (false, ⟨2, .joint [1, 2, 3] [4, 5, 6]⟩) := rfl
example : finalWrite (.failed true) = some (false, ⟨3, .stable [4, 5, 6]⟩) := rfl
example : finalWrite .synced = some (true, ⟨3, .stable [4, 5, 6]⟩) := rfl

/-- The append fails and the joint entry survives. The stopped disk
uses the sender's membership boundary. -/
example : MembershipLog.LeaderLog initialMembership [some (.joint [1, 2, 3] [1, 4, 5])] 0 := by
  let joint := Configuration.joint [1, 2, 3] [1, 4, 5]
  let decode (_ : Entry) := some joint
  let election : List Action := [.timeout 1, .request 0, .reply 0, .propose 1 101]
  let sender := (run election).getD {}
  let before := (step voters sender (.sendAppend 1 2 0 1)).getD {}
  let batch : Append := ⟨1, 2, 1, { prevIndex := 0, prevTerm := 0, entries := [⟨1, 101⟩], leaderCommit := 0 }⟩
  let stopped := ((before.nodes 2).afterFailedAppend batch (.suffix 1)).getD {}
  have reached : Reached voters sender := run_reaches election .initial rfl
  have delivered : StorageContinues voters sender before := .next .here (.sendAppend 1 2 0 1) rfl
  let leader : ReplicaState := { hard := ⟨1, some 1, 0, 0⟩, role := .leader (.stable [1, 2, 3]) ⟨1, 1, [1, 2]⟩ rfl }
  have source : MembershipLog.LeaderLog initialMembership ((sender.nodes 1).entries.map decode) 0 :=
    .configuration (leader := leader) (limit := maxTerm) (change := .start [1, 4, 5]) (.start []) rfl rfl rfl rfl rfl
  rcases MembershipLog.failed_append_recovers_membership_log (append := batch) (prev := 0) (count := 1)
      (stopped := stopped) (disk := .suffix 1) reached.with_storage delivered rfl rfl
      decode initialMembership (.start []) source with old | copied
  · have missing := old.1.length_le
    change 1 ≤ 0 at missing
    omega
  · exact copied.2

/-- The commit moves past data before the next joint entry. A follower
that has only the previous stable configuration and one that has the
joint entry still need a common voter. -/
example : ∃ voter : UInt64, [1, 4].contains voter = true ∧ [4, 5, 7, 8].contains voter = true := by
  let old := Configuration.stable [1, 2, 3]
  let joint := Configuration.joint [1, 2, 3] [1, 4, 5]
  let stable := Configuration.stable [1, 4, 5]
  let changed := Configuration.joint [1, 4, 5] [7, 8, 9]
  let first : ReplicaState :=
    { hard := ⟨1, some 1, 0, 0⟩, role := .leader old ⟨1, 1, [1, 2]⟩ rfl }
  let second : ReplicaState :=
    { hard := ⟨1, some 1, 1, 1⟩, role := first.role, leaderMembership := some ⟨1, joint⟩ }
  let third : ReplicaState :=
    { hard := ⟨1, some 1, 1, 3⟩, role := first.role, leaderMembership := some ⟨2, stable⟩ }
  have started : MembershipLog.LeaderLog initialMembership [] 0 := .start []
  have wroteJoint : MembershipLog.LeaderLog initialMembership [some joint] 0 :=
    .configuration (leader := first) (limit := maxTerm) (change := .start [1, 4, 5]) started rfl rfl rfl rfl rfl
  have completedJoint := wroteJoint.commit (through := 1) (by decide) (by decide)
  have wroteFinal : MembershipLog.LeaderLog initialMembership [some joint, some stable] 1 :=
    .configuration (leader := second) (limit := maxTerm) (change := .finish) completedJoint rfl rfl rfl rfl rfl
  have committed := wroteFinal.data.commit (through := 3) (by decide) (by decide)
  have wroteNext : MembershipLog.LeaderLog initialMembership [some joint, some stable, none, some changed] 3 :=
    .configuration (leader := third) (limit := maxTerm) (change := .start [7, 8, 9]) committed rfl rfl rfl rfl rfl
  exact MembershipLog.LeaderLog.recovered_quorums_intersect wroteNext.data wroteNext.data rfl 0 2
    [1, 4].contains [4, 5, 7, 8].contains rfl rfl

/-- One replica has a snapshot of the joint entry and the final entry
in its log. The other has a snapshot of the final entry and a newer
joint entry in its log. Both majorities need the final entry's voters.
The two cuts at the first image also intersect if the final write is lost. -/
example :
    (∃ voter : UInt64, [4, 5].contains voter = true ∧ [5, 6, 7, 8].contains voter = true) ∧
    (∃ voter : UInt64, [4, 5].contains voter = true ∧ [1, 2, 5, 6].contains voter = true) := by
  let old := Configuration.stable [1, 2, 3]
  let joint := Configuration.joint [1, 2, 3] [4, 5, 6]
  let stable := Configuration.stable [4, 5, 6]
  let next := Configuration.joint [4, 5, 6] [7, 8, 9]
  let leader : ReplicaState :=
    { hard := ⟨2, some 4, 1, 2⟩, role := .leader stable ⟨4, 2, [4, 5]⟩ rfl,
      leaderMembership := some ⟨2, stable⟩ }
  have before : MembershipLog.LeaderLog initialMembership [some joint] 1 := .start _
  let finalLeader : ReplicaState :=
    { hard := ⟨1, some 1, 1, 1⟩, role := .leader old ⟨1, 1, [1, 2]⟩ rfl,
      leaderMembership := some ⟨1, joint⟩ }
  let finalWritten : ReplicaState :=
    { finalLeader with hard := ⟨1, some 1, 1, 2⟩, leaderMembership := some ⟨2, stable⟩ }
  let disk : MembershipLog.MembershipWriteResult := ⟨[some joint, some stable], none⟩
  have appended : appendMembership finalLeader 1 maxTerm .finish = some finalWritten := rfl
  have written : MembershipLog.writeMembership finalLeader [some joint] 1 maxTerm .finish (.failed true) =
      some disk := rfl
  have pending : MembershipLog.LeaderLog initialMembership disk.slots 1 :=
    MembershipLog.writeMembership_keeps_boundary before rfl rfl rfl appended written
  have reopened : MembershipLog.LeaderLog ⟨1, joint⟩ [some stable] 0 :=
    pending.reopen (applied := 1) (keep := 2) (by decide) (by decide)
  have lost : MembershipLog.LeaderLog ⟨1, joint⟩ [] 0 :=
    pending.reopen (applied := 1) (keep := 1) (by decide) (by decide)
  have restored : MembershipLog.LeaderLog initialMembership [some joint, some stable] 2 :=
    pending.commit (by decide) (by decide)
  let jointWritten : ReplicaState :=
    { leader with hard := ⟨2, some 4, 2, 3⟩, leaderMembership := some ⟨3, next⟩ }
  have changed : MembershipLog.LeaderLog initialMembership [some joint, some stable, some next] 2 :=
    .configuration (leader := leader) (next := jointWritten) (limit := maxTerm) (change := .start [7, 8, 9])
      restored rfl rfl rfl rfl rfl
  exact ⟨pending.compacted_cut_quorums_intersect (through := 2) (cutA := 2) (cutB := 3) (imageA := 1) (imageB := 2)
    changed rfl (by decide) (by decide) (by decide) (by decide) (by decide) (by decide) (by decide) (by decide)
    [4, 5].contains [5, 6, 7, 8].contains rfl rfl,
    reopened.recovered_quorums_intersect lost rfl 1 0 [4, 5].contains [1, 2, 5, 6].contains rfl rfl⟩

/-- The native result commits a joint entry after a snapshot. The model
advances one slot. A campaign from the snapshot's voters still needs a
vote from a replica that matched the entry. -/
example :
    MembershipLog.LeaderLog ⟨7, .stable [1, 2, 3]⟩ [some (.joint [1, 2, 3] [4, 5, 6])] 1 ∧
      (∃ voter, 8 ≤ Native.commitMatches #[1, 2, 4, 5] #[8, 8, 8, 8] voter ∧ [2, 3].contains voter = true) := by
  let old := Configuration.stable [1, 2, 3]
  let joint := Configuration.joint [1, 2, 3] [4, 5, 6]
  let snapshot : Membership := ⟨7, old⟩
  let before : ReplicaState :=
    { hard := ⟨2, some 1, 1, 7⟩, role := .leader old ⟨1, 2, [1, 2]⟩ rfl, leaderMembership := some snapshot }
  let after : ReplicaState :=
    { hard := ⟨2, some 1, 2, 8⟩, role := before.role, leaderMembership := some ⟨8, joint⟩ }
  have empty : MembershipLog.LeaderLog snapshot [] 0 := .start []
  have written : MembershipLog.LeaderLog snapshot [some joint] 0 :=
    .configuration (leader := before) (next := after) (limit := maxTerm) (change := .start [4, 5, 6])
      empty rfl rfl rfl rfl rfl
  let peers : Array UInt64 := #[1, 2, 4, 5]
  let indexes : Array UInt64 := #[8, 8, 8, 8]

  -- C found no older entries after the snapshot. Use the search result
  -- to advance the same membership boundary as the full term scan.
  have advanced : (7 : UInt64).toNat < (Native.commit after 7 #[2] peers indexes).toNat := by
    rw [← commitWindow_eq after 7 0 #[2] peers indexes (by simp) (by simp [after]) rfl rfl]
    decide +kernel

  refine ⟨(written.advance_native after 7 #[2] peers indexes rfl rfl (by decide)).1, ?_⟩
  exact written.native_commit_intersects_recovered_election empty rfl after rfl 7 #[2] peers indexes
    rfl (by decide) advanced 0 ⟨3, 3, [2, 3]⟩ rfl

/-- A grant from the new side can complete a joint campaign. The votes
from both sides are still backed by the same durable grant history. -/
example :
    let configuration := Configuration.joint [1, 2, 3] [4, 5, 6]
    let campaign : Campaign := ⟨1, 2, [1, 2, 4]⟩
    let grants : List Grant := [⟨1, 2, 1⟩, ⟨2, 2, 1⟩, ⟨4, 2, 1⟩, ⟨5, 2, 1⟩]
    let counted := recordGrant configuration campaign ⟨5, 2, 2, true⟩
    GrantHistory.Supported grants counted ∧ elected configuration counted = true := by
  dsimp only
  refine ⟨(GrantHistory.record_supported (configuration := .joint [1, 2, 3] [4, 5, 6])
    (g := (⟨5, 2, 1⟩ : Grant)) ?_ (by simp) rfl).2, rfl⟩
  intro voter member
  simp only [List.mem_cons, List.not_mem_nil, or_false] at member
  rcases member with rfl | rfl | rfl <;> simp

/-- The reply completes the joint election and preserves the voters that
started it. A reply in a higher term ends the ballot instead. -/
example :
    let configuration := Configuration.joint [1, 2, 3] [4, 5, 6]
    let campaign : Campaign := ⟨1, 2, [1, 2, 4]⟩
    let state : ReplicaState := { hard := ⟨2, some 1, 0, 0⟩, role := .candidate configuration campaign }
    (receiveVoteReply state ⟨5, 2, 2, true⟩).role.ballot = some (configuration, ⟨1, 2, [5, 1, 2, 4]⟩) ∧
      (receiveVoteReply state ⟨5, 2, 3, true⟩).role.ballot = none := ⟨rfl, rfl⟩

private def fromRecoveredJoint (write : VoteWrite) : Option (UInt64 × Option (Configuration × Campaign)) := do
  let state : ReplicaState := { hard := ⟨2, some 1, 2, 3⟩, role := .follower }
  let joint := Configuration.joint [1, 2, 3] [4, 5, 6]
  let ready ← writeCampaign state initialMembership [none, some joint, none] 4 maxTerm write
  some (ready.durable.term, ready.live.bind fun replica => replica.role.ballot)

example : (fromRecoveredJoint .written).map (fun result =>
    (result.1, result.2.map fun (voters, campaign) => (voters, campaign.votes))) =
    some (3, some (.joint [1, 2, 3] [4, 5, 6], [4])) := rfl
example : fromRecoveredJoint .lost = some (2, none) := rfl
example : fromRecoveredJoint .survived = some (3, none) := rfl

private def recoveredBallot (write : VoteWrite) : Option CampaignWrite :=
  let state : ReplicaState := { hard := ⟨2, some 1, 2, 3⟩, role := .follower }
  let joint := Configuration.joint [1, 2, 3] [1, 4, 5]
  writeCampaign state initialMembership [none, some joint, none] 4 maxTerm write

/-- The two sides share voter one. There is one request for it, and no
requests for the candidate or from a start that returned a write error. -/
example : (recoveredBallot .written).map (fun r => (r.voteFlights 7 9).map (·.ticket.voter)) = some [1, 2, 3, 5] := by decide
example : (recoveredBallot .lost).map (fun r => (r.voteFlights 7 9).length) = some 0 := rfl
example : (recoveredBallot .survived).map (fun r => (r.voteFlights 7 9).length) = some 0 := rfl

private def firstJointVote : Cluster := { network := [.request 1 ⟨3, 4, 2, 3⟩], grants := [⟨4, 3, 4⟩] }

example : GrantHistory.Supported ((deliverVote firstJointVote 0 .written).getD {}).grants ⟨4, 3, [1, 4]⟩ := by
  let result := (recoveredBallot .written).getD ⟨⟨0, none, 0, 0⟩, none⟩
  let live : ReplicaState := { hard := ⟨3, some 4, 2, 3⟩, role := .candidate (.joint [1, 2, 3] [1, 4, 5]) ⟨4, 3, [4]⟩ }
  let flight : VoteFlight := ⟨⟨7, 9, 1, 3⟩, 4, 2, 3⟩
  exact GrantHistory.receive_first_campaign_grant (result := result) (live := live) (flight := flight)
    (origin := 7) (token := flight.ticket) (name := 9) (rest := (result.voteFlights 7 9).drop 1)
    (cluster := firstJointVote) (slot := 0) (write := .written) (grant := ⟨1, 3, 4⟩)
    (configuration := .joint [1, 2, 3] [1, 4, 5])
    (state := { hard := ⟨2, some 1, 2, 3⟩, role := .follower }) (snapshot := initialMembership)
    (entries := [none, some (.joint [1, 2, 3] [1, 4, 5]), none]) (self := 4) (limit := maxTerm)
    rfl rfl List.mem_cons_self rfl rfl rfl rfl rfl

private def lastJointVote : Cluster := {
  network := [.request 5 ⟨2, 1, 0, 0⟩]
  grants := [⟨1, 2, 1⟩, ⟨2, 2, 1⟩, ⟨4, 2, 1⟩] }

/-- The new side's synced vote completes the joint ballot. The ticket
cannot be used again or delivered by a different driver. A failed
write publishes no new grant. -/
example :
    let after := (deliverVote lastJointVote 0 .written).getD {}
    let flight : VoteFlight := ⟨⟨1, 9, 5, 2⟩, 1, 0, 0⟩
    GrantHistory.Supported after.grants ⟨1, 2, [5, 1, 2, 4]⟩ ∧
      consumeVote 1 2 [] flight.ticket = none ∧
      consumeVote 2 2 [flight] flight.ticket = none ∧
      (deliverVote lastJointVote 0 .survived).map Cluster.network = some lastJointVote.network := by
  dsimp only
  let configuration := Configuration.joint [1, 2, 3] [4, 5, 6]
  let state : ReplicaState := { hard := ⟨2, some 1, 0, 0⟩, role := .candidate configuration ⟨1, 2, [1, 2, 4]⟩ }
  let flight : VoteFlight := ⟨⟨1, 9, 5, 2⟩, 1, 0, 0⟩
  have consumed : consumeVote 1 2 [flight] flight.ticket = some (flight, []) := rfl
  refine ⟨?_, consumeVote_no_replay consumed, rfl, rfl⟩
  apply GrantHistory.receive_ticketed_grant (cluster := lastJointVote) (slot := 0) (write := .written)
    (grant := ⟨5, 2, 1⟩) state consumed ?_ rfl rfl rfl ?_ (configuration := configuration) rfl
  · intro sent member configuration campaign active
    have same : sent = flight := List.mem_singleton.mp member
    subst sent
    simp [state] at active
    rw [← active.2]
  · intro configuration campaign ballot
    simp [state, Role.ballot] at ballot
    rw [← ballot.2]
    intro voter member
    simp only [List.mem_cons, List.not_mem_nil, or_false] at member
    rcases member with rfl | rfl | rfl <;> simp [lastJointVote]

end QuorumKit.Raft.History.Examples
