import QuorumKit.ClusterHistory

namespace QuorumKit.ClusterHistory.Changing

private def rules : Rules := {
  initial := .stable [1]
  decode := fun command => match command with
    | 100 => .barrier
    | 101 => .voters (.joint [1] [2])
    | 102 => .voters (.stable [2])
    | 103 => .voters (.joint [2] [3])
    | 104 => .voters (.stable [3])
    | _ => .data
}

private def ship (sender recipient : Peer) (previous count : Nat) : List Event :=
  [.send sender recipient previous count, .append 0, .count 0]

private def play (events : List Event) : Option Run := events.foldlM (step rules) {}

private theorem play_continues (events : List Event) {first before after : Run}
    (path : Continues rules first before)
    (played : events.foldlM (step rules) before = some after) : Continues rules first after := by
  induction events generalizing before with
  | nil =>
    cases Option.some.inj played
    exact path
  | cons event rest ih =>
    cases taken : step rules before event with
    | none => simp [List.foldlM_cons, taken] at played
    | some next =>
      apply ih (.next path event taken)
      simpa [List.foldlM_cons, taken] using played

private theorem play_reaches (events : List Event) {before after : Run}
    (reached : Reached rules before) (played : events.foldlM (step rules) before = some after) : Reached rules after :=
  (play_continues events .here played).reached reached

private def learnerReady : List Event :=
  [.start 1 .written, .propose 1 100, .commit 1] ++ ship 1 2 0 1

private def survivingConfiguration (survives : Bool) : Option (Configuration × Nat) :=
  (play (learnerReady ++ [.failConfigure 1 101 (.start [2]) survives, .restart 1, .start 1 .written])).bind
    fun run => (run.replica rules 1).role.ballot.map fun (configuration, _) => (configuration, run.wins.length)

-- The second ballot is live in both cases. It can win on its self vote
-- only when the failed write left the old configuration on disk.
#guard survivingConfiguration false = some (.stable [1], 2)
#guard survivingConfiguration true = some (.joint [1] [2], 1)

#guard (play (learnerReady ++ [.failConfigure 1 101 (.start [2]) true, .send 1 2 1 1])).isNone

private def interruptedJointWrite : List Event :=
  learnerReady ++ [.failConfigure 1 101 (.start [2]) true, .restart 1]

-- The reopened replica forgot commit. The new record still has the
-- original prefix in the write history.
#guard (play interruptedJointWrite).bind (fun run => do
    let write ← run.cluster.proposals.head?
    some (write.leader, write.prior, write.entry, (run.cluster.nodes 1).committed)) =
  some (1, [⟨1, 100⟩], ⟨1, 101⟩, 0)

example {run : Run} (played : play interruptedJointWrite = some run)
    (recorded : (⟨1, [⟨1, 100⟩], ⟨1, 101⟩⟩ : Proposal) ∈ run.cluster.proposals) :
    ∃ before, Reached rules before ∧ (before.cluster.nodes 1).entries = [⟨1, 100⟩] ∧
      1 ≤ (before.cluster.nodes 1).committed := by
  have decoded : (rules.decode 101).configuration = some (.joint [1] [2]) := rfl
  obtain ⟨before, _, _, reached, _, _, _, log, _, drained, _, _⟩ :=
    (play_reaches _ .initial played).configuration_write_drained recorded decoded
  exact ⟨before, reached, log.symm, drained⟩

private def jointSteps : List Event :=
  [.configure 1 101 (.start [2])] ++ ship 1 2 1 1 ++ [.commit 1]

private def firstJoint : List Event := learnerReady ++ jointSteps

#guard (play learnerReady).bind (fun before => do
    let after ← jointSteps.foldlM (step rules) before
    let old := before.cluster.nodes 1
    let next := after.cluster.nodes 1
    some (old.hard.term, next.hard.term, old.committed, next.committed, next.campaign.isSome)) =
  some (1, 1, 1, 2, true)

example {before after : Run} (played : jointSteps.foldlM (step rules) before = some after)
    (term : (before.cluster.nodes 1).hard.term = (after.cluster.nodes 1).hard.term)
    {campaign : Campaign} (active : (after.cluster.nodes 1).campaign = some campaign) :
    (before.cluster.nodes 1).entries.take (before.cluster.nodes 1).committed <+:
      (after.cluster.nodes 1).entries.take (after.cluster.nodes 1).committed :=
  (play_continues jointSteps .here played).commit_prefix_in_campaign 1 term active

#guard (play firstJoint).map (fun run => run.cluster.commits.map fun record =>
    (record.term, record.entries.map Entry.command)) = some [(1, [100, 101]), (1, [100])]

example {run : Run} (played : play firstJoint = some run) {record : CommitRecord}
    (recorded : record ∈ run.cluster.commits) {campaign : Campaign}
    (active : (run.cluster.nodes record.leader).campaign = some campaign)
    (term : (run.cluster.nodes record.leader).hard.term = record.term) :
    let node := run.cluster.nodes record.leader
    record.entries <+: node.entries.take node.committed :=
  (play_reaches _ .initial played).own_commit_in_live_campaign recorded active term

example {run : Run} (played : play firstJoint = some run) {record : CommitRecord}
    (recorded : record ∈ run.cluster.commits) :
    ∃ before : Run, ∃ write ∈ before.cluster.proposals, write.leader = record.leader ∧
      write.entry.term = record.term ∧ write.prior ++ [write.entry] = record.entries := by
  obtain ⟨before, _, reached, _, _, choice⟩ := (play_reaches _ .initial played).commit_has_quorum recorded
  exact ⟨before, choice.original_write reached⟩

#guard (play firstJoint).bind (fun run => do
    let later ← run.cluster.commits[0]?
    let earlier ← run.cluster.commits[1]?
    let voters := rules.membership { entries := later.entries }
    let atCut := rules.membership { entries := earlier.entries }
    some (voters.index, atCut.index, atCut.configuration.transitionSide)) = some (2, 0, [1])

example {run : Run} (played : play firstJoint = some run) {record : CommitRecord}
    (recorded : record ∈ run.cluster.commits) (unique : UniqueWrites run.cluster.proposals) :
    ∃ before : Run, (∀ older ∈ before.cluster.commits, older ∈ run.cluster.commits) ∧
      VotersFromCommit rules before record.entries (rules.membership { entries := record.entries }) := by
  obtain ⟨before, _, reached, later, taken, choice⟩ := (play_reaches _ .initial played).commit_has_quorum recorded
  have path := (Continues.next .here _ taken).trans later
  exact ⟨before, fun _ member => path.keeps_commits member,
    choice.voters_from_commit reached (unique.of_subset path.keeps_proposals)⟩

-- The receiver relearns commit from a heartbeat queued before both
-- replicas stopped. The sending leader does not need to reopen.
private def learnedJointAfterReopen : List Event :=
  firstJoint ++ [.send 1 2 2 0, .crash 1, .crash 2, .restart 2, .append 0]

#guard (play learnedJointAfterReopen).map (fun run =>
    ((run.cluster.nodes 1).online, (run.cluster.nodes 2).committed, (run.cluster.nodes 2).entries)) =
  some (false, 2, [⟨1, 100⟩, ⟨1, 101⟩])

example {run : Run} (played : play learnedJointAfterReopen = some run)
    (unique : UniqueWrites run.cluster.proposals) (learned : (run.cluster.nodes 2).committed = 2) :
    ∃ record ∈ run.cluster.commits, record.term ≤ (run.cluster.nodes 2).hard.term ∧
      2 ≤ record.entries.length ∧ record.entries.take 2 <+: (run.cluster.nodes 2).entries := by
  have positive : 0 < (run.cluster.nodes 2).committed := learned ▸ (by decide : 0 < 2)
  have known := (play_reaches _ .initial played).learned_commit_term unique 2 positive
  simpa only [learned] using known

example {run : Run} (played : play interruptedJointWrite = some run)
    (unique : UniqueWrites run.cluster.proposals)
    (recorded : (⟨1, [⟨1, 100⟩], ⟨1, 101⟩⟩ : Proposal) ∈ run.cluster.proposals) :
    ∃ before, Reached rules before ∧ ∃ record ∈ before.cluster.commits,
      record.term ≤ 1 ∧ [⟨1, 100⟩] <+: record.entries ∧
      (record.leader = 1 → record.term = 1 → record.entries = [⟨1, 100⟩]) := by
  have decoded : (rules.decode 101).configuration = some (.joint [1] [2]) := rfl
  obtain ⟨before, _, _, record, reached, _, _, _, member, drained⟩ :=
    (play_reaches _ .initial played).configuration_write_after_commit unique recorded decoded (by decide)
  exact ⟨before, reached, record, member, drained.term, drained.covers, drained.same_writer_term⟩

private def beforeJointCampaign : List Event := firstJoint ++ [.crash 1, .restart 1]

private def jointCampaign : List Event := beforeJointCampaign ++ [.start 2 .written]

private def queuedVote (events : List Event) : Option (Peer × Peer × UInt64 × UInt64 × UInt64) := do
  let run ← play events
  let .request voter request ← run.cluster.network[0]? | none
  some (voter, request.candidate, request.term, request.lastLogTerm, request.lastLogIndex)

#guard queuedVote jointCampaign = some (1, 2, 2, 1, 2)
#guard (queuedVote (firstJoint ++ [.crash 1, .restart 1, .start 2 .survived])).isNone
#guard queuedVote (jointCampaign ++ [.drop 1, .crash 2, .restart 2]) = some (1, 2, 2, 1, 2)
#guard (queuedVote (jointCampaign ++ [.drop 0])).isNone

private def diskLogAt (peer : Peer) (events : List Event) :=
  (play events).map fun run => (run.cluster.nodes peer).diskLog

#guard diskLogAt 1 learnerReady = some ([⟨1, 100⟩], 1, 1)
#guard diskLogAt 1 (learnerReady ++ [.failConfigure 1 101 (.start [2]) false, .restart 1]) = diskLogAt 1 learnerReady
#guard diskLogAt 1 (learnerReady ++ [.failConfigure 1 101 (.start [2]) true, .restart 1]) = some ([⟨1, 100⟩, ⟨1, 101⟩], 1, 2)

#guard diskLogAt 2 (firstJoint ++ [.start 2 .survived, .restart 2]) = diskLogAt 2 firstJoint
#guard diskLogAt 1 (jointCampaign ++ [.request 0 .survived, .restart 1]) = diskLogAt 1 jointCampaign
#guard diskLogAt 2 (jointCampaign ++ [.request 0 .written, .reply 0]) = diskLogAt 2 jointCampaign

#guard (play (jointCampaign ++ [.request 0 .survived, .reply 0])).isNone

-- The vote reply elects the joint candidate. Its write and the log at
-- election are still in the history after the writer stops and reopens.
private def jointWinnerWrite : List Event :=
  jointCampaign ++ [.request 0 .written, .reply 0, .propose 2 100, .crash 2, .restart 2]

#guard (play jointWinnerWrite).bind (fun run => run.wins.head?.map fun win =>
    (win.campaign.candidate, win.campaign.term, win.entries)) = some (2, 2, [⟨1, 100⟩, ⟨1, 101⟩])

#guard (play jointWinnerWrite).bind (fun run => run.cluster.proposals.head?.map fun write =>
    (write.leader, write.prior, write.entry)) = some (2, [⟨1, 100⟩, ⟨1, 101⟩], ⟨2, 100⟩)

example {run : Run} (played : play jointWinnerWrite = some run)
    (recorded : (⟨2, [⟨1, 100⟩, ⟨1, 101⟩], ⟨2, 100⟩⟩ : Proposal) ∈ run.cluster.proposals) :
    ∃ win ∈ run.wins, win.campaign.candidate = 2 ∧ win.campaign.term = 2 ∧ win.entries <+: [⟨1, 100⟩, ⟨1, 101⟩] :=
  (play_reaches _ .initial played).write_has_winner recorded

example {run : Run} (played : play jointWinnerWrite = some run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) {win : Win} (elected : win ∈ run.wins)
    (first : record.term = 1) (second : win.campaign.term = 2) (unique : UniqueWrites run.cluster.proposals)
    (older : ∀ prior ∈ run.cluster.commits, prior.term < record.term → prior.entries <+: record.entries)
    (preceding : ∀ other ∈ run.wins, other.campaign.term = 2 → ∀ prior ∈ run.cluster.commits,
      (prior.term < record.term ∨ prior.term = record.term ∧ prior.entries.length < record.entries.length) →
      prior.entries <+: other.entries)
    (writer : ∀ other ∈ run.wins, other.campaign.term = 1 → other.campaign.candidate = record.leader) :
    record.entries <+: win.entries := by
  obtain ⟨_, _, reached, later, taken, choice⟩ := (play_reaches _ .initial played).commit_has_quorum recorded
  have path := (Continues.next .here _ taken).trans later
  have laterTerm : record.term < 2 := by
    rw [first]
    decide
  have onlyWriter : ∀ other ∈ run.wins, other.campaign.term = record.term → other.campaign.candidate = record.leader :=
    fun other member term => writer other member (term.trans first)
  have noneBetween : ∀ other : Win, record.term < other.campaign.term → other.campaign.term < 2 → False := by
    intro other afterCommit beforeWin
    rw [first] at afterCommit
    have low := UInt64.lt_iff_toNat_lt.mp afterCommit
    have high := UInt64.lt_iff_toNat_lt.mp beforeWin
    change 1 < other.campaign.term.toNat at low
    change other.campaign.term.toNat < 2 at high
    omega

  apply choice.term_covers_prefix_on_sides reached path unique laterTerm onlyWriter _ _ win elected second
  · exact fun other _ olderTerm newerTerm => (noneBetween other olderTerm newerTerm).elim
  · intro other member term missing
    apply choice.common_side_for_later_win reached path unique member missing onlyWriter older
    · exact fun intermediate _ olderTerm newerTerm => (noneBetween intermediate olderTerm (term ▸ newerTerm)).elim
    · exact fun prior stored order => preceding other member term prior (path.keeps_commits stored) order

example {run : Run} (played : play jointWinnerWrite = some run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) {win : Win} (won : win ∈ run.wins)
    (unique : UniqueWrites run.cluster.proposals) (covered : record.entries <+: win.entries)
    (drains : ∀ write ∈ run.cluster.proposals, (rules.membership { entries := win.entries }).index = write.prior.length + 1 →
      write.prior ++ [write.entry] <+: win.entries → ¬ write.prior ++ [write.entry] <+: record.entries →
      ∀ source ∈ run.cluster.commits, DrainingCommit write source → write.prior <+: record.entries) :
    ∃ side, (rules.membership { entries := record.entries }).configuration.HasSide side ∧ win.configuration.HasSide side := by
  have final := play_reaches _ .initial played
  obtain ⟨_, _, reached, later, taken, choice⟩ := final.commit_has_quorum recorded
  have path := (Continues.next .here _ taken).trans later
  have left := choice.voters_from_commit reached (unique.of_subset path.keeps_proposals)
  obtain ⟨voters, right⟩ := final.winner_voters_from_commit unique won
  rw [voters]
  exact left.common_side (left := { entries := record.entries }) (right := { entries := win.entries }) right
    (fun _ _ _ copied missing => (missing (copied.trans covered)).elim) drains

-- The voter can answer a request after its candidate stops. It compares
-- the tip in the queued request, and the stopped candidate cannot win.
#guard (play (jointCampaign ++ [.crash 2, .request 0 .written])).bind (fun (run : Run) =>
    match run.cluster.network[0]? with
    | some (Message.grant vote) => some (vote.voter, vote.term, vote.candidate)
    | _ => none) = some (1, 2, 2)
example {voting after : Run} (played : play (jointCampaign ++ [.crash 2]) = some voting)
    (delivered : step rules voting (.request 0 .written) = some after)
    (sent : after.cluster.network = .grant ⟨1, 2, 2⟩ :: voting.cluster.network) :
    ∃ starting, Reached rules starting ∧
      LogAtLeastAsCurrent (starting.cluster.nodes 2).entries (voting.cluster.nodes 1).entries := by
  obtain ⟨starting, _, reached, _, _, _, compared⟩ :=
    (play_reaches _ .initial played).new_grant_compares_records delivered sent
  exact ⟨starting, reached, compared⟩

private def beforeJointReply : List Event := [.crash 1, .restart 1, .drop 1]

#guard (play (jointCampaign ++ [.request 0 .written] ++ beforeJointReply)).bind (fun run => do
    let .candidate _ campaign := (run.replica rules 2).role | none
    let grant ← run.cluster.grants.head?
    some (campaign.term, (run.cluster.nodes 2).entries.map Entry.command, grant.voter, grant.term, grant.candidate)) =
  some (2, [100, 101], 1, 2, 2)

example {voting voted counting : Run} (played : play jointCampaign = some voting)
    (cast : step rules voting (.request 0 .written) = some voted)
    (missing : (⟨1, 2, 2⟩ : Grant) ∉ voting.cluster.grants) (recorded : (⟨1, 2, 2⟩ : Grant) ∈ voted.cluster.grants)
    (waited : beforeJointReply.foldlM (step rules) voted = some counting) {configuration campaign}
    (role : (counting.replica rules 2).role = .candidate configuration campaign) (term : 2 = campaign.term) :
    LogAtLeastAsCurrent (counting.cluster.nodes 2).entries (voting.cluster.nodes 1).entries :=
  (play_reaches _ .initial played).remote_grant_compares_waiting_log cast missing recorded (by decide)
    (play_continues _ .here waited) role term

private def grantSurvives : List Event := jointCampaign ++ [.request 0 .written] ++ beforeJointReply

private def finishJointCampaign : List Event := [.reply 0, .crash 2, .restart 2]

#guard (play (grantSurvives ++ finishJointCampaign)).bind (fun run => do
    let win ← run.wins.head?
    some (win.campaign.candidate, win.campaign.term, win.entries.map Entry.command,
      win.campaign.votes.contains 1 && win.campaign.votes.contains 2)) = some (2, 2, [100, 101], true)

example {voting voted last : Run} {win : Win} (played : play jointCampaign = some voting)
    (cast : step rules voting (.request 0 .written) = some voted)
    (waited : (beforeJointReply ++ finishJointCampaign).foldlM (step rules) voted = some last)
    (won : win ∈ last.wins) (counted : 1 ∈ win.campaign.votes)
    (missing : (⟨1, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ voting.cluster.grants)
    (recorded : (⟨1, win.campaign.term, win.campaign.candidate⟩ : Grant) ∈ voted.cluster.grants) :
    LogAtLeastAsCurrent win.entries (voting.cluster.nodes 1).entries :=
  (play_reaches _ .initial played).grant_compares_winner cast (play_continues _ .here waited) won counted missing recorded

example {voting voted last : Run} {win : Win} (played : play beforeJointCampaign = some voting)
    (cast : step rules voting (.start 2 .written) = some voted)
    (waited : ([Event.request 0 .written] ++ beforeJointReply ++ finishJointCampaign).foldlM (step rules) voted = some last)
    (won : win ∈ last.wins) (candidate : win.campaign.candidate = 2) (counted : 2 ∈ win.campaign.votes)
    (missing : (⟨2, win.campaign.term, 2⟩ : Grant) ∉ voting.cluster.grants)
    (recorded : (⟨2, win.campaign.term, 2⟩ : Grant) ∈ voted.cluster.grants) :
    LogAtLeastAsCurrent win.entries (voting.cluster.nodes 2).entries :=
  (play_reaches _ .initial played).grant_compares_winner cast (play_continues _ .here waited) won counted
    (candidate.symm ▸ missing) (candidate.symm ▸ recorded)

example {voting voted last : Run} {win : Win} (played : play jointCampaign = some voting)
    (cast : step rules voting (.request 0 .written) = some voted)
    (waited : (beforeJointReply ++ finishJointCampaign).foldlM (step rules) voted = some last)
    (won : win ∈ last.wins) (counted : 1 ∈ win.campaign.votes)
    (missing : (⟨1, win.campaign.term, win.campaign.candidate⟩ : Grant) ∉ voting.cluster.grants)
    (recorded : (⟨1, win.campaign.term, win.campaign.candidate⟩ : Grant) ∈ voted.cluster.grants)
    (unique : UniqueWrites last.cluster.proposals) {write : Proposal} (member : write ∈ last.cluster.proposals)
    (matched : (voting.cluster.nodes 1).entries[write.prior.length]? = some write.entry)
    (writer : ∀ other ∈ last.cluster.proposals, other.entry.term = write.entry.term → other.leader = write.leader)
    (intervening : ∀ other ∈ last.cluster.proposals, write.entry.term < other.entry.term →
      other.entry.term < win.campaign.term → write.prior ++ [write.entry] <+: other.prior) :
    write.prior ++ [write.entry] <+: win.entries := by
  have votingReached := play_reaches _ .initial played
  have path := play_continues _ .here waited
  have reached := path.reached (Reached.next votingReached _ cast)
  have fresh := votingReached.grant_compares_winner cast path won counted missing recorded
  exact reached.winner_covers_matched_write votingReached unique won member fresh matched writer intervening

#guard (play grantSurvives).bind (fun run => (run.cluster.network[0]?).map fun
  | .grant grant => (grant.voter, grant.candidate, grant.term)
  | _ => (0, 0, 0)) = some (1, 2, 2)

example {run : Run} (played : play grantSurvives = some run)
    (queued : Message.grant ⟨1, 2, 2⟩ ∈ run.cluster.network) :
    GrantHistory.Holds (run.cluster.nodes 2).hard ⟨2, 2, 2⟩ :=
  (play_reaches _ .initial played).grant_has_self_vote queued

example {run : Run} (played : play grantSurvives = some run)
    (queued : Message.grant ⟨1, 2, 2⟩ ∈ run.cluster.network) :
    ∃ starting voting, Reached rules starting ∧ Reached rules voting ∧
      LogAtLeastAsCurrent (starting.cluster.nodes 2).entries (voting.cluster.nodes 1).entries := by
  obtain ⟨starting, _, voting, _, _, prior, delivered, _, _, _, _, _, compared⟩ :=
    (play_reaches _ .initial played).queued_grant_compares_records queued
  exact ⟨starting, voting, prior, delivered, compared⟩

private def interruptedRemoteVote : List Event :=
  jointCampaign ++ [.request 0 .survived, .drop 0, .restart 1]

#guard (play interruptedRemoteVote).map (fun run =>
    run.cluster.grants.take 1 |>.map fun grant => (grant.voter, grant.term, grant.candidate)) = some [(1, 2, 2)]

example {run : Run} (played : play interruptedRemoteVote = some run)
    (recorded : (⟨1, 2, 2⟩ : Grant) ∈ run.cluster.grants) :
    ∃ starting voting, Reached rules starting ∧ Reached rules voting ∧
      LogAtLeastAsCurrent (starting.cluster.nodes 2).entries (voting.cluster.nodes 1).entries := by
  obtain ⟨starting, _, voting, _, _, _, prior, delivered, _, _, _, _, _, _, compared⟩ :=
    (play_reaches _ .initial played).remote_grant_compares_records recorded (by decide)
  exact ⟨starting, voting, prior, delivered, compared⟩

#guard (play (jointCampaign ++ [.crash 2, .request 0 .written, .reply 0])).isNone

#guard (play (jointCampaign ++ [.request 0 .written, .reply 0])).map (fun run =>
    run.wins.map fun win => (win.configuration, win.campaign.term, win.campaign.votes)) =
    some [(.joint [1] [2], 2, [1, 2]), (.stable [1], 1, [1])]

-- The grant is still queued when the candidate restarts its campaign.
-- Counting it cannot elect the candidate in the new term.
#guard (play (jointCampaign ++ [.request 0 .written, .start 2 .written, .reply 1])).map (fun run =>
    run.wins.map (·.campaign.term)) = some [1]

#guard (play (jointCampaign ++ [.drop 0, .crash 2, .restart 2, .start 2 .written])).map (fun run =>
    ((run.cluster.nodes 2).hard.term, run.cluster.grants.take 2 |>.map Grant.term)) = some (3, [3, 2])

private def interruptedFinalAppend : List Event :=
  firstJoint ++ [.configure 1 102 .finish, .send 1 2 2 1, .failAppend 0 (.suffix 1), .restart 2]

#guard diskLogAt 2 interruptedFinalAppend = some ([⟨1, 100⟩, ⟨1, 101⟩, ⟨1, 102⟩], 1, 3)

-- The recovered configuration uses the final voters. The earlier joint
-- commit covers the log that the writer drained before that change.
#guard (play interruptedFinalAppend).bind (fun run => do
    let node := run.cluster.nodes 2
    let voters := rules.membership node
    let record ← run.cluster.commits.head?
    some (voters.index, voters.configuration, node.committed, record.entries.map Entry.command)) =
  some (3, .stable [2], 0, [100, 101])

example {run : Run} (played : play interruptedFinalAppend = some run) (unique : UniqueWrites run.cluster.proposals)
    {cut : List Entry} (shared : cut <+: (run.cluster.nodes 2).entries)
    (covers : ∀ record ∈ run.cluster.commits, record.entries <+: cut) :
    (rules.membership (run.cluster.nodes 2)).configuration.HasSide
      (rules.membership { entries := cut }).configuration.transitionSide :=
  ((play_reaches _ .initial played).disk_voters_from_commit unique 2).has_side_after shared
    (fun _ _ record member _ => covers record member)

example {run : Run} (played : play interruptedFinalAppend = some run)
    (present : (run.cluster.nodes 2).entries[2]? = some ⟨1, 102⟩) :
    Issued run.cluster.proposals 2 ⟨1, 102⟩ :=
  (play_reaches _ .initial played).disk_entry_origin present

example {run : Run} (played : play (interruptedFinalAppend ++ [.crash 1]) = some run)
    {append : Append} (queued : run.cluster.network[0]? = some (.append append))
    (index : append.request.prevIndex = 2) (present : append.request.entries[0]? = some ⟨1, 102⟩) :
    Issued run.cluster.proposals 2 ⟨1, 102⟩ := by
  have origin := (play_reaches _ .initial played).queued_entry_origin (List.mem_of_getElem? queued) present
  simpa [index] using origin

-- A heartbeat sent before the final write can arrive after the final
-- entry is on the receiver disk and its sender has stopped.
private def replayBeforeFinalWrite : List Event :=
  firstJoint ++ [.send 1 2 2 0, .configure 1 102 .finish, .send 1 2 2 1,
    .append 0, .drop 0, .drop 0, .crash 1]

#guard (play replayBeforeFinalWrite).bind (fun run => do
    let .append append ← run.cluster.network[0]? | none
    some (append.request.prevIndex, append.through, (run.cluster.nodes 1).online)) = some (2, 2, false)

#guard diskLogAt 2 (replayBeforeFinalWrite ++ [.append 0]) =
  some ([⟨1, 100⟩, ⟨1, 101⟩, ⟨1, 102⟩], 1, 3)

example {run after : Run} (played : play replayBeforeFinalWrite = some run)
    {append : Append} (queued : run.cluster.network[0]? = some (.append append))
    (taken : step rules run (.append 0) = some after)
    {write : Proposal} (recorded : write ∈ run.cluster.proposals)
    (writer : append.sender = write.leader) (term : append.term = write.entry.term)
    (copied : write.prior ++ [write.entry] <+: (run.cluster.nodes append.recipient).entries) :
    write.prior ++ [write.entry] <+: (after.cluster.nodes append.recipient).entries :=
  (play_reaches _ .initial played).same_writer_append_keeps_prefix queued taken recorded writer term copied

-- The next append can fail at the cut and leave the same final prefix
-- in place for another reopen.
#guard diskLogAt 2 (interruptedFinalAppend ++ [.propose 1 100, .send 1 2 3 1, .failAppend 0 (.suffix 0), .restart 2]) =
  some ([⟨1, 100⟩, ⟨1, 101⟩, ⟨1, 102⟩], 1, 3)

/-- The final record survives a failed append. Reopen sees its new
voters. The old leader needs a successful replay before it can commit. -/
private def firstHandoff : List Event :=
  interruptedFinalAppend ++ [.append 0, .count 0, .commit 1, .start 2 .survived, .restart 2, .start 2 .written]

#guard (play firstHandoff).map (fun run => run.wins.map fun win =>
    (win.campaign.candidate, win.campaign.term, win.configuration)) =
    some [(2, 3, .stable [2]), (1, 1, .stable [1])]

#guard (play firstHandoff).bind (fun run => do
    let record ← run.cluster.commits.head?
    let win ← run.wins.head?
    some (record.leader, record.term, record.entries.map Entry.command, win.campaign.votes,
      (run.cluster.nodes 2).entries.map Entry.command)) =
  some (1, 1, [100, 101, 102], [2], [100, 101, 102])

-- An old leader sends a new command before the recipient's self vote.
-- The failed append leaves the final configuration on disk. After the
-- next self vote survives, the old batch arrives in an earlier term.
private def handoffWithOldReplay : List Event :=
  interruptedFinalAppend ++ [.propose 1 100, .send 1 2 3 1, .failAppend 0 (.suffix 0), .restart 2,
    .start 2 .survived, .restart 2, .append 0, .start 2 .written]

#guard (play handoffWithOldReplay).map (fun run =>
    ((run.cluster.nodes 2).entries, (run.cluster.nodes 2).hard.term,
      run.cluster.grants.map fun grant => (grant.voter, grant.term), run.wins.head?.map (·.configuration))) =
  some ([⟨1, 100⟩, ⟨1, 101⟩, ⟨1, 102⟩], 3, [(2, 3), (2, 2), (1, 1)], some (.stable [2]))

example {written voting voted : Run} (played : play interruptedFinalAppend = some written)
    (path : Continues rules written voting) (cast : step rules voting (.start 2 .survived) = some voted)
    (missing : (⟨2, 2, 2⟩ : Grant) ∉ voting.cluster.grants) (granted : (⟨2, 2, 2⟩ : Grant) ∈ voted.cluster.grants)
    {entries : List Entry} (copied : entries <+: (written.cluster.nodes 2).entries)
    (compatible : ∀ atDisk, Reached rules atDisk → Continues rules atDisk voting →
      (⟨2, 2, 2⟩ : Grant) ∉ atDisk.cluster.grants → ∀ append,
      Message.append append ∈ atDisk.cluster.network → append.recipient = 2 →
      (written.cluster.nodes 2).hard.term ≤ append.term → append.term ≤ 2 → AppendFitsPrefix append entries) :
    entries <+: (voted.cluster.nodes 2).entries :=
  (path.keeps_prefix_until_grant (play_reaches _ .initial played) cast missing granted copied compatible).2

-- A failed write does not add a reply. After a successful replay the
-- leader can count the reply even if the follower has since stopped.
private def queuedFinalReply : List Event :=
  interruptedFinalAppend ++ [.append 0, .crash 2]

#guard (play (queuedFinalReply ++ [.count 0])).map (fun run =>
  ((run.cluster.nodes 2).online, (run.cluster.nodes 1).matchIndex 2)) = some (false, 3)

example {run after : Run} (played : play queuedFinalReply = some run)
    (counted : step rules run (.count 0) = some after) :
    ∃ append written, run.cluster.network[0]? = some (.acknowledged append) ∧
      Reached rules written ∧ Continues rules written run ∧
      (written.cluster.nodes append.recipient).hard.term = (run.cluster.nodes append.sender).hard.term ∧
      append.through ≤ (written.cluster.nodes append.recipient).entries.length ∧
      append.through ≤ (after.cluster.nodes append.sender).matchIndex append.recipient := by
  obtain ⟨append, written, selected, reached, later, term, fits, score⟩ :=
    (play_reaches _ .initial played).counted_append_follows_write counted
  exact ⟨append, written, selected, reached, later, term, fits, score ▸ Nat.le_max_right _ _⟩

example {run after : Run} (played : play queuedFinalReply = some run)
    (counted : step rules run (.count 0) = some after) :
    ∃ (append : Append) (written : Run), run.cluster.network[0]? = some (.acknowledged append) ∧
      append.request.entries <+: (run.cluster.nodes append.sender).entries.drop append.request.prevIndex ∧
      append.request.entries.map Entry.term <+:
        ((written.cluster.nodes append.recipient).entries.drop append.request.prevIndex).map Entry.term := by
  obtain ⟨append, written, selected, _, _, sender, follower, _⟩ :=
    (play_reaches _ .initial played).counted_append_covers_both_logs counted
  exact ⟨append, written, selected, sender, follower⟩

-- The final entry survived the failed write. Send a heartbeat at that
-- index after reopen and stop the receiver before counting its reply.
private def queuedFinalHeartbeat : List Event :=
  interruptedFinalAppend ++ [.drop 0, .send 1 2 3 0, .append 0, .crash 2]

#guard (play queuedFinalHeartbeat).bind (fun run => do
    let .acknowledged append ← run.cluster.network[0]? | none
    some (append.through, append.request.entries, append.request.endTerm Entry.term)) = some (3, [], 1)

#guard (play (queuedFinalHeartbeat ++ [.count 0])).map (fun run =>
    ((run.cluster.nodes 2).online, (run.cluster.nodes 1).matchIndex 2)) = some (false, 3)

example {run after : Run} (played : play queuedFinalHeartbeat = some run)
    (counted : step rules run (.count 0) = some after) :
    ∃ (append : Append) (written : Run), run.cluster.network[0]? = some (.acknowledged append) ∧
      termAt Entry.term (run.cluster.nodes append.sender).log append.through = some (append.request.endTerm Entry.term) ∧
      termAt Entry.term (written.cluster.nodes append.recipient).log append.through =
        some (append.request.endTerm Entry.term) := by
  obtain ⟨append, written, selected, _, _, _, _, _, _, _, sender, receiver, _⟩ :=
    (play_reaches _ .initial played).counted_append_covers_both_logs counted
  exact ⟨append, written, selected, sender, receiver⟩

-- Keep the score at index 3 after dropping its reply. A heartbeat at
-- index 2 cannot replace it, and a later local append does not move it.
private def carriedFinalScore : List Event :=
  queuedFinalHeartbeat ++ [.count 0, .drop 0, .drop 0, .restart 2] ++
    ship 1 2 2 0 ++ [.drop 0, .drop 0, .propose 1 100]

#guard (play carriedFinalScore).map (fun run =>
    ((run.cluster.nodes 1).entries.length, (run.cluster.nodes 1).matchIndex 2,
      run.cluster.network.any fun packet => match packet with
        | .acknowledged append => append.through == 3
        | _ => false)) = some (4, 3, false)

example {run : Run} (played : play carriedFinalScore = some run)
    {campaign : Campaign} (active : (run.cluster.nodes 1).campaign = some campaign)
    (score : (run.cluster.nodes 1).matchIndex 2 = 3) :
    ∃ written, Reached rules written ∧
      termAt Entry.term (written.cluster.nodes 2).log 3 = termAt Entry.term (run.cluster.nodes 1).log 3 := by
  have positive : 0 < (run.cluster.nodes 1).matchIndex 2 := score.symm ▸ (by decide : 0 < 3)
  obtain ⟨_, _, written, _, _, _, _, saved, _, _, _, _, _, last, leader, voter, _⟩ :=
    (play_reaches _ .initial played).match_score_follows_reply 1 2 active positive
  rw [last, score] at leader voter
  exact ⟨written, saved, voter.trans leader.symm⟩

example {run : Run} (played : play carriedFinalScore = some run)
    (unique : UniqueWrites run.cluster.proposals) {campaign : Campaign}
    (active : (run.cluster.nodes 1).campaign = some campaign)
    (score : (run.cluster.nodes 1).matchIndex 2 = 3) :
    ∃ written, Reached rules written ∧ Continues rules written run ∧
      (run.cluster.nodes 1).entries.take 3 <+: (written.cluster.nodes 2).entries := by
  have positive : 0 < (run.cluster.nodes 1).matchIndex 2 := score.symm ▸ (by decide : 0 < 3)
  obtain ⟨written, saved, earlier, _, covered⟩ :=
    (play_reaches _ .initial played).match_score_has_prefix unique 1 2 active positive
  exact ⟨written, saved, earlier, score ▸ covered⟩

example {run : Run} (played : play carriedFinalScore = some run)
    {campaign : Campaign} (active : (run.cluster.nodes 1).campaign = some campaign)
    (localEntry : (run.cluster.nodes 1).entries[3]? = some ⟨1, 100⟩)
    (term : (run.cluster.nodes 1).hard.term = 1) :
    ∃ write ∈ run.cluster.proposals, write.leader = 1 ∧ write.prior.length = 3 ∧ write.entry = ⟨1, 100⟩ :=
  (play_reaches _ .initial played).live_term_entry_is_local 1 active localEntry term.symm

-- The old leader can still commit the final configuration with the
-- new voter's saved score. Its next entry has not reached that voter.
#guard (play (carriedFinalScore ++ [.commit 1])).bind (fun run => do
    let record ← run.cluster.commits.head?
    some (record.leader, record.term, record.index, record.entries.map Entry.command)) =
  some (1, 1, 3, [100, 101, 102])

#guard (play (carriedFinalScore ++ [.commit 1])).bind (fun run => do
    let record ← run.cluster.commits.head?
    let voters := rules.membership { entries := record.entries }
    some (voters.index, voters.configuration, (run.cluster.nodes 1).entries.length)) =
  some (3, .stable [2], 4)

example {run : Run} (played : play (carriedFinalScore ++ [.commit 1]) = some run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) :
    ∃ before : Run, Reached rules before ∧
      replicated (rules.membership { entries := record.entries }).configuration
        ((before.cluster.nodes record.leader).commitMatches record.leader) record.index = true := by
  obtain ⟨before, _, reached, _, _, choice⟩ := (play_reaches _ .initial played).commit_has_quorum recorded
  exact ⟨before, reached, choice.prefix_quorum reached⟩

example {run : Run} (played : play (carriedFinalScore ++ [.commit 1]) = some run)
    (unique : UniqueWrites run.cluster.proposals) {record : CommitRecord}
    (recorded : record ∈ run.cluster.commits) :
    ∃ before after, Reached rules before ∧ Continues rules after run ∧
      step rules before (.commit record.leader) = some after ∧ CommitChoice rules before record ∧
      ∀ voter, record.index ≤ (before.cluster.nodes record.leader).commitMatches record.leader voter →
        CommitCopy rules before record voter :=
  (play_reaches _ .initial played).commit_prefix_has_quorum unique recorded

/-- With both changed voters offline, the third set can still order a
command. It was elected from the final configuration on its disk. -/
private def secondHandoff : List Event :=
  firstHandoff ++ [.propose 2 100, .commit 2] ++ ship 2 3 0 4 ++
    [.configure 2 103 (.start [3])] ++ ship 2 3 4 1 ++ [.commit 2, .configure 2 104 .finish] ++
    ship 2 3 5 1 ++ [.commit 2, .crash 1, .crash 2, .crash 3, .restart 3,
      .start 3 .written, .propose 3 100, .commit 3, .propose 3 301, .commit 3]

#guard (play secondHandoff).map (fun run => (run.wins.map fun win =>
    (win.campaign.candidate, win.configuration), (run.cluster.nodes 3).committed)) =
    some ([(3, .stable [3]), (2, .stable [2]), (1, .stable [1])], 8)

example {run : Run} (played : play secondHandoff = some run) {campaign : Campaign}
    (active : (run.cluster.nodes 3).campaign = some campaign)
    (electedHere : elected (run.startingVoters 3) campaign = true)
    (ready : ∃ record ∈ run.cluster.commits, record.term = campaign.term)
    (noHigher : ∀ win ∈ run.wins, win.campaign.term ≤ campaign.term)
    {prior : CommitRecord} (recorded : prior ∈ run.cluster.commits) :
    prior.entries.length ≤ (run.cluster.nodes 3).committed :=
  (play_reaches _ .initial played).read_floor_without_higher_win 3 active electedHere ready noHigher recorded

private def afterWriteInvocation : List Event := [.propose 3 302, .commit 3]

#guard (play (secondHandoff ++ afterWriteInvocation)).map (fun run =>
    ((run.cluster.nodes 3).committed, (run.cluster.nodes 3).entries[8]?.map Entry.command)) = some (9, some 302)

example {invocation response : Run} (invoked : play secondHandoff = some invocation)
    (responded : afterWriteInvocation.foldlM (step rules) invocation = some response)
    {write : Proposal} (fresh : write ∉ invocation.cluster.proposals) (submitted : write ∈ response.cluster.proposals)
    {record prior : CommitRecord} (recorded : record ∈ response.cluster.commits)
    (committed : record.entries[write.prior.length]? = some write.entry) (earlier : prior ∈ invocation.cluster.commits) :
    prior.entries.length < write.prior.length + 1 := by
  have later := play_continues afterWriteInvocation .here responded
  exact Nat.lt_succ_of_le (later.new_proposal_after_invocation (play_reaches _ .initial invoked)
    fresh submitted recorded committed earlier)

-- The middle voter's first self vote survives the failed write. The
-- ledger accounts for it even though that ballot never ran.
#guard (play secondHandoff).map (fun run => run.cluster.grants.map fun grant => (grant.voter, grant.term)) =
  some [(3, 4), (2, 3), (2, 2), (1, 1)]

example {run : Run} (played : play secondHandoff = some run) {a b : Proposal}
    (first : a ∈ run.cluster.proposals) (second : b ∈ run.cluster.proposals)
    (writer : a.leader = b.leader) (term : a.entry.term = b.entry.term) (index : a.prior.length = b.prior.length) :
    a = b :=
  (play_reaches secondHandoff .initial played).writes_same_writer_term_index first second writer term index

example {run : Run} (played : play secondHandoff = some run) {write : Proposal}
    (recorded : write ∈ run.cluster.proposals) :
    ∃ voters campaign, campaign.candidate = write.leader ∧ campaign.term = write.entry.term ∧
      elected voters campaign = true ∧ GrantHistory.Supported run.cluster.grants campaign :=
  (play_reaches secondHandoff .initial played).write_has_leader recorded

example {run : Run} (played : play secondHandoff = some run) (peer : Peer) :
    (run.cluster.nodes peer).HasDiskTip :=
  (play_reaches secondHandoff .initial played).disk_tip peer

example {run : Run} (played : play secondHandoff = some run) (peer : Peer) :
    OrderedTerms (run.cluster.nodes peer).hard.term (run.cluster.nodes peer).entries :=
  (play_reaches secondHandoff .initial played).disk_terms peer

example {run : Run} (played : play secondHandoff = some run) {append : Append}
    (queued : Message.append append ∈ run.cluster.network) :
    ∃ voters campaign, append.sender = campaign.candidate ∧ append.term = campaign.term ∧
      elected voters campaign = true ∧ GrantHistory.Supported run.cluster.grants campaign := by
  obtain ⟨_, _, voters, campaign, _, _, _, leader, term, quorum, votes⟩ :=
    (play_reaches secondHandoff .initial played).queued_append_has_leader queued
  exact ⟨voters, campaign, leader, term, quorum, votes⟩

example {run : Run} (played : play secondHandoff = some run) {append : Append}
    (queued : Message.append append ∈ run.cluster.network)
    (term : (run.cluster.nodes append.sender).hard.term = append.term)
    (active : (run.cluster.nodes append.sender).campaign.isSome = true) :
    append.through ≤ (run.cluster.nodes append.sender).entries.length := by
  obtain ⟨_, _, _, grew, fits, _⟩ :=
    (play_reaches secondHandoff .initial played).queued_append_in_live_log queued term active
  exact Nat.le_trans fits grew.length_le

example {run : Run} (played : play secondHandoff = some run) {win : Win} (recorded : win ∈ run.wins) :
    ∃ before started, Reached rules before ∧ Continues rules started run ∧
      step rules before (.start win.campaign.candidate .written) = some started ∧
      win.configuration = (rules.membership (before.cluster.nodes win.campaign.candidate)).configuration ∧
      win.entries = (before.cluster.nodes win.campaign.candidate).entries ∧
      (started.cluster.nodes win.campaign.candidate).hard.term = win.campaign.term :=
  (play_reaches secondHandoff .initial played).winner_start recorded

example {run : Run} (played : play secondHandoff = some run) {record : CommitRecord}
    (recorded : record ∈ run.cluster.commits) :
    ∃ before after, Reached rules before ∧ Continues rules after run ∧
      step rules before (.commit record.leader) = some after ∧ CommitChoice rules before record :=
  (play_reaches secondHandoff .initial played).commit_has_quorum recorded

example {run : Run} (played : play secondHandoff = some run) : GrantHistory.Ledger run.cluster :=
  (play_reaches secondHandoff .initial played).grant_ledger

example {run : Run} (played : play secondHandoff = some run) {peer : Peer} {campaign : Campaign}
    (active : (run.cluster.nodes peer).campaign = some campaign) :
    campaign.term = (run.cluster.nodes peer).hard.term :=
  (play_reaches secondHandoff .initial played).ballots_at_term peer campaign active

example {run : Run} (played : play secondHandoff = some run) {win : Win} (recorded : win ∈ run.wins) :
    elected win.configuration win.campaign = true ∧ GrantHistory.Supported run.cluster.grants win.campaign :=
  (play_reaches secondHandoff .initial played).winning_quorum recorded

example {run : Run} (played : play secondHandoff = some run) {win : Win} (won : win ∈ run.wins)
    {record : CommitRecord} (committed : record ∈ run.cluster.commits) (older : record.term < win.campaign.term) :
    record.entries <+: win.entries :=
  (play_reaches secondHandoff .initial played).safe_history.leader_complete win won record committed older

example {run : Run} (played : play jointWinnerWrite = some run) {a b : Win}
    (first : a ∈ run.wins) (second : b ∈ run.wins) (term : a.campaign.term = b.campaign.term) :
    a.campaign.candidate = b.campaign.candidate :=
  (play_reaches jointWinnerWrite .initial played).safe_history.election_agrees a first b second term

-- The final write reaches voter 2 before voter 1 counts its reply.
-- Voter 2 wins from the new configuration while voter 1 can still commit.
private def beforeOldCommit : List Event :=
  firstJoint ++ [.configure 1 102 .finish, .send 1 2 2 1, .append 0, .start 2 .written]

private def winBeforeOldCommit : List Event := beforeOldCommit ++ [.count 0, .commit 1]

#guard (play beforeOldCommit).bind (fun run => do
    let win ← run.wins.head?
    let record ← run.cluster.commits.head?
    some (win.campaign.term, record.term, record.index)) = some (2, 1, 2)

#guard (play winBeforeOldCommit).bind (fun run => do
    let win ← run.wins.head?
    let record ← run.cluster.commits.head?
    some (win.campaign.term, record.term, record.index, win.entries.map Entry.command)) = some (2, 1, 3, [100, 101, 102])

example {run : Run} (played : play winBeforeOldCommit = some run) {win : Win} (won : win ∈ run.wins)
    {record : CommitRecord} (committed : record ∈ run.cluster.commits) (older : record.term < win.campaign.term) :
    record.entries <+: win.entries :=
  (play_reaches winBeforeOldCommit .initial played).safe_history.leader_complete win won record committed older

#guard (play (beforeOldCommit ++ [.send 1 2 3 0, .append 0])).map (fun run =>
    ((rules.membership (run.cluster.nodes 1)).configuration, (run.cluster.nodes 2).hard.term,
      run.cluster.network[0]?.any (fun | .acknowledged _ => true | _ => false))) = some (.stable [2], 2, false)

example {run : Run} (played : play beforeOldCommit = some run) {campaign : Campaign}
    (active : (run.cluster.nodes 1).campaign = some campaign)
    (electedHere : elected (run.startingVoters 1) campaign = true)
    (ready : ∃ record ∈ run.cluster.commits, record.term = campaign.term)
    (contacts : Peer → Bool) (quorum : hasQuorum (rules.membership (run.cluster.nodes 1)).configuration contacts = true)
    (fresh : ∀ voter, contacts voter = true → ∃ written, Continues rules run written ∧
      (written.cluster.nodes voter).hard.term = campaign.term) {win : Win} (won : win ∈ run.wins)
    (higher : campaign.term < win.campaign.term) : False :=
  UInt64.not_le.mpr higher ((play_reaches _ .initial played).read_contacts_exclude_higher_win
    1 active electedHere ready contacts quorum fresh win won)

private def relearnAfterHandoff : List Event := secondHandoff ++ [.restart 2] ++ ship 3 2 6 1

#guard (play relearnAfterHandoff).map (fun run => (((run.cluster.nodes 2).committed, (run.cluster.nodes 3).committed),
    ((run.cluster.nodes 2).entries.take 7).map Entry.command)) = some ((7, 8), [100, 101, 102, 100, 103, 104, 100])

example {run : Run} (played : play relearnAfterHandoff = some run)
    (follower : 7 ≤ (run.cluster.nodes 2).committed) (leader : 7 ≤ (run.cluster.nodes 3).committed) :
    (run.cluster.nodes 2).entries.take 7 = (run.cluster.nodes 3).entries.take 7 :=
  (play_reaches relearnAfterHandoff .initial played).disk_commits_agree 2 3 7 follower leader

example {run checked : Run} (played : play relearnAfterHandoff = some run) {campaign : Campaign}
    (active : (run.cluster.nodes 3).campaign = some campaign)
    (electedHere : elected (run.startingVoters 3) campaign = true)
    (ready : ∃ record ∈ run.cluster.commits, record.term = campaign.term)
    {fence : Nat} {sent : Peer → Nat → Append → Prop} (streams : Peer → AppendFlights)
    (contacts : ∀ peer, (streams peer).ContactsAfter fence (sent peer)
      (fun _ packet => Changing.FreshAppendTrace rules run checked 3 peer campaign.term packet))
    (quorum : hasQuorum (rules.membership (run.cluster.nodes 3)).configuration
      (fun peer => decide (peer = 3 ∨ fence < (streams peer).lastAck)) = true)
    (record : CommitRecord) (committed : record ∈ run.cluster.commits) :
    record.entries.length ≤ (run.cluster.nodes 3).committed :=
  (play_reaches _ .initial played).fresh_read_floor 3 active electedHere ready streams contacts quorum record committed

private def applyAfterHandoff : List AppliedRun.Action :=
  relearnAfterHandoff.map .raft ++ [.apply 2, .apply 2, .apply 3, .apply 3, .raft (.crash 2), .raft (.restart 2),
    .raft (.send 3 2 7 0), .raft (.append 0), .apply 2, .apply 2]

#guard (applyAfterHandoff.foldlM (AppliedRun.step rules) {}).map (fun app =>
    (app.applied 2, app.history.map fun applied => (applied.peer, applied.index, applied.entry.command))) =
    some (2, [(2, 2, 101), (2, 1, 100), (3, 2, 101), (3, 1, 100), (2, 2, 101), (2, 1, 100)])

private theorem applied_play_reaches {before after : AppliedRun} (events : List AppliedRun.Action)
    (reached : AppliedRun.Reached rules before) (played : events.foldlM (AppliedRun.step rules) before = some after) :
    AppliedRun.Reached rules after := by
  induction events generalizing before with
  | nil => simp at played; exact played ▸ reached
  | cons action more ih =>
    cases taken : before.step rules action with
    | none => simp [List.foldlM_cons, taken] at played
    | some next => exact ih (.next reached action taken) (by simpa [List.foldlM_cons, taken] using played)

example {app : AppliedRun} (played : applyAfterHandoff.foldlM (AppliedRun.step rules) {} = some app)
    {a b : ApplyRecord} (first : a ∈ app.history) (second : b ∈ app.history) (index : a.index = b.index) :
    a.entry = b.entry :=
  (applied_play_reaches applyAfterHandoff .initial played).apply_records_agree first second index

example {app : AppliedRun} (played : applyAfterHandoff.foldlM (AppliedRun.step rules) {} = some app)
    (cursor : app.applied 2 = 2) :
    ∃ record ∈ app.run.cluster.commits, ∃ entry, record.entries[1]? = some entry ∧
      (⟨2, 2, entry⟩ : ApplyRecord) ∈ app.history := by
  have reached := applied_play_reaches applyAfterHandoff .initial played
  obtain ⟨record, committed, _, covered⟩ := reached.capture_prefix 2 (by rw [cursor]; decide)
  exact ⟨record, committed, covered 1 (by rw [cursor]; decide)⟩

private def reopenedJointImage : Option (Configuration × Configuration × List Nat) := do
  let run ← play (secondHandoff ++ [.restart 2])
  let record ← run.cluster.commits.head?
  let last ← record.entries[4]?
  let image := rules.snapshotMembership (record.entries.take 5)
  let disk := run.snapshotDisk 2 3
  let compacted : SnapshotRecovery.Disk := ⟨5, disk.installedSuffix 5 last.term⟩
  let saved ← compacted.recoverVoters (fun entry => (rules.decode entry.command).configuration) image last.term true
  some (image.configuration, saved.configuration, compacted.entries.map Entry.command)

-- The joint image replaces an older compacted prefix. The final
-- configuration in the matching suffix remains active after reopen.
#guard reopenedJointImage = some (.joint [2] [3], .stable [3], [104])

-- The older replica knows commit through 7. A newer image at 8 has no
-- matching local record to keep. Reopen must not lose the old commit.
example {run : Run} (played : play relearnAfterHandoff = some run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits)
    (advances : (run.cluster.nodes 2).committed ≤ 8) {last : Entry} (boundary : record.entries[7]? = some last)
    (mismatch : (run.snapshotDisk 2 6).termAt 8 ≠ some last.term) :
    let disk := run.snapshotDisk 2 6
    let after : SnapshotRecovery.Disk := { disk with entries := disk.entries.take 1 }
    let node := run.cluster.nodes 2
    after.recoverSuffix 8 last.term true = some [] ∧
      (record.entries.take 8).take node.committed = node.entries.take node.committed ∧
      appendLog Entry.term node.log { prevIndex := 0, prevTerm := 0, entries := record.entries.take 8, leaderCommit := 8 } =
        some { node.log with committed := 8, entries := record.entries.take 8 } := by
  dsimp only
  have cut := SnapshotRecovery.Published.cut mismatch 1
  have reached := play_reaches relearnAfterHandoff .initial played
  obtain ⟨suffix, recovered, keeps, _⟩ := reached.reopen_snapshot recorded 2 (by decide) advances boundary cut
  obtain ⟨replayed, sameSuffix, merged⟩ := reached.reopen_snapshot_matches_append recorded 2
    (by decide) advances (Nat.le_refl 8) boundary cut
  cases Option.some.inj (sameSuffix.symm.trans recovered)
  have empty := cut.recover (show 6 < 8 by decide)
  rw [SnapshotRecovery.Disk.installedSuffix, ite_eq_right mismatch, recovered] at empty
  cases Option.some.inj empty
  exact ⟨recovered, by simpa using keeps, by simpa using merged⟩

private def sentImage : List Event := relearnAfterHandoff ++ [.send 3 2 0 8]

#guard (play (sentImage ++ [.append 0])).map (fun run =>
    ((run.cluster.nodes 2).entries.map Entry.command, (run.cluster.nodes 2).committed)) =
    some ([100, 101, 102, 100, 103, 104, 100, 301], 8)

example {run : Run} (played : play sentImage = some run) {record : CommitRecord} (recorded : record ∈ run.cluster.commits)
    {append : Append} (queued : run.cluster.network[0]? = some (.append append))
    (whole : append.request = { prevIndex := 0, prevTerm := 0, entries := record.entries.take 8, leaderCommit := 8 })
    (beforeImage : (run.cluster.nodes append.recipient).committed ≤ 8)
    (online : (run.cluster.nodes append.recipient).online = true)
    (current : (run.cluster.nodes append.recipient).hard.term ≤ append.term)
    {last : Entry} (boundary : record.entries[7]? = some last) :
    ∃ after, Reached rules after ∧ (after.cluster.nodes append.recipient).committed = 8 ∧
      after.cluster.network[0]? = some (.acknowledged append) := by
  have reached := play_reaches sentImage .initial played
  have published := SnapshotRecovery.Published.unchanged (disk := run.snapshotDisk append.recipient 6)
    (index := 8) (term := last.term)
  obtain ⟨after, _, continued, _, _, commit, _, ack⟩ := reached.deliver_snapshot_as_append recorded queued whole
    (Nat.le_refl 8) (show 6 < 8 by decide) beforeImage online current boundary published
  exact ⟨after, continued.reached reached, commit, ack⟩

example {run : Run} (played : play relearnAfterHandoff = some run) {record : CommitRecord}
    (recorded : record ∈ run.cluster.commits) {voters campaign} {won : elected voters campaign = true}
    (leading : (run.replica rules 3).role = .leader voters campaign won)
    (sending : (run.cluster.nodes 3).online = true) (receiving : (run.cluster.nodes 2).online = true)
    (advertised : 8 ≤ (run.cluster.nodes 3).committed) (beforeImage : (run.cluster.nodes 2).committed ≤ 8)
    (current : (run.cluster.nodes 2).hard.term ≤ (run.cluster.nodes 3).hard.term)
    {last : Entry} (boundary : record.entries[7]? = some last) :
    let disk := run.snapshotDisk 2 6
    let image := rules.snapshotMembership (record.entries.take 8)
    ∃ after suffix, Reached rules after ∧ (after.cluster.nodes 2).committed = 8 ∧
      after.snapshotDisk 2 image.index = ⟨8, suffix⟩ ∧
      (disk.recoverVoters (fun entry => (rules.decode entry.command).configuration) image last.term true).map
        Membership.configuration = some (rules.membership (after.cluster.nodes 2)).configuration := by
  have reached := play_reaches relearnAfterHandoff .initial played
  have published := SnapshotRecovery.Published.unchanged (disk := run.snapshotDisk 2 6)
    (index := 8) (term := last.term)
  obtain ⟨after, suffix, continued, _, _, committed, _, disk, voters⟩ :=
    reached.install_committed_image recorded leading sending receiving
      (by decide) (show 6 < 8 by decide) advertised beforeImage current boundary published
  exact ⟨after, suffix, continued.reached reached, committed, disk, voters⟩

private def afterImage : List Event := sentImage ++ [.append 0, .crash 3, .restart 3, .start 3 .written,
  .propose 3 100, .commit 3, .propose 3 302, .commit 3, .send 3 2 8 2, .append 0]

#guard (play afterImage).map (fun run =>
    ((run.cluster.nodes 2).entries[9]?.map Entry.command, (run.cluster.nodes 2).committed)) = some (some 302, 10)

example {run : Run} (played : play afterImage = some run) {record : CommitRecord}
    (recorded : record ∈ run.cluster.commits) (committed : 10 ≤ (run.cluster.nodes 2).committed)
    (fits : 8 ≤ record.entries.length) :
    let apply := fun commands (entry : Entry) => entry.command :: commands
    let image := (record.entries.take 8).foldl apply []
    let log := (run.cluster.nodes 2).entries.take 10
    (log.drop 8).foldl apply image = log.foldl apply [] := by
  dsimp only
  exact (play_reaches afterImage .initial played).replay_after_image recorded 2 (by decide) committed fits _ _ _ rfl

private def beforeInstall : List AppliedRun.Action := relearnAfterHandoff.map .raft ++ [.apply 2, .apply 2]

example {app : AppliedRun} (played : beforeInstall.foldlM (AppliedRun.step rules) {} = some app)
    {record : CommitRecord} (recorded : record ∈ app.run.cluster.commits)
    {voters campaign} {won : elected voters campaign = true}
    (leading : (app.run.replica rules 3).role = .leader voters campaign won)
    (sending : (app.run.cluster.nodes 3).online = true) (receiving : (app.run.cluster.nodes 2).online = true)
    (advertised : 8 ≤ (app.run.cluster.nodes 3).committed) (beforeImage : (app.run.cluster.nodes 2).committed ≤ 8)
    (cursor : app.applied 2 ≤ 8) (current : (app.run.cluster.nodes 2).hard.term ≤ (app.run.cluster.nodes 3).hard.term)
    {last : Entry} (boundary : record.entries[7]? = some last) :
    ∃ after suffix, AppliedRun.Reached rules after ∧ after.run.snapshotDisk 2 8 = ⟨8, suffix⟩ ∧
      after.applied 2 = 8 ∧ (⟨2, 8, last⟩ : ApplyRecord) ∈ after.history := by
  have reached := applied_play_reaches beforeInstall .initial played
  have published := SnapshotRecovery.Published.unchanged (disk := app.run.snapshotDisk 2 6)
    (index := 8) (term := last.term)
  obtain ⟨after, suffix, replayed, _, _, applied, _, disk, covered⟩ := reached.install_and_replay_image
    recorded leading sending receiving (by decide) (show 6 < 8 by decide) advertised beforeImage cursor
    current boundary published
  obtain ⟨entry, present, logical⟩ := covered 7 (by decide)
  cases Option.some.inj (present.symm.trans boundary)
  exact ⟨after, suffix, replayed, disk, applied, logical⟩

private def installImage : List AppliedRun.Action := sentImage.map .raft ++ [.raft (.append 0)]

private def partialApply := installImage ++ List.replicate 5 (AppliedRun.Action.apply 2)

#guard (partialApply.foldlM (AppliedRun.step rules) {}).bind (fun app => do
    let node := app.run.cluster.nodes 2
    let index := app.applied 2
    let disk := app.run.snapshotDisk 2 2
    let term ← disk.termAt index
    let image := rules.snapshotMembership (node.entries.take index)
    let recovered ← disk.recoverSuffix index term true
    let voters ← disk.recoverVoters (fun entry => (rules.decode entry.command).configuration) image term true
    some (index, node.committed, image.configuration, recovered.map Entry.command, voters.configuration)) =
    some (5, 8, .joint [2] [3], [104, 100, 301], .stable [3])

example {app : AppliedRun} (played : partialApply.foldlM (AppliedRun.step rules) {} = some app)
    (cursor : app.applied 2 = 5) (commit : 5 ≤ (app.run.cluster.nodes 2).committed)
    {term : UInt64} (saved : (app.run.snapshotDisk 2 2).termAt 5 = some term)
    {disk : SnapshotRecovery.Disk} (published : SnapshotRecovery.Published (app.run.snapshotDisk 2 2) 5 term disk) :
    disk.recoverSuffix 5 term true = some (app.run.snapshotDisk 2 5).entries := by
  have reached := applied_play_reaches partialApply .initial played
  obtain ⟨_, _, _, _, recovered, _⟩ := reached.reopen_captured_image 2 (by rw [cursor]; decide)
    (cursor.symm ▸ commit) (cursor.symm ▸ saved) (cursor.symm ▸ published)
  simpa only [cursor] using recovered

private def recapturedImage := afterImage.map AppliedRun.Action.raft ++ List.replicate 10 (AppliedRun.Action.apply 2)

#guard (recapturedImage.foldlM (AppliedRun.step rules) {}).map (fun app =>
    let entries := (app.run.cluster.nodes 2).entries
    let base := rules.snapshotMembership (entries.take 5)
    let delta := (entries.take (app.applied 2)).drop 5
    let image := MembershipLog.snapshotAt base (delta.map fun entry => (rules.decode entry.command).configuration)
      delta.length
    (base.configuration, image.index, image.configuration, delta.map Entry.command)) =
    some (.joint [2] [3], 10, .stable [3], [104, 100, 301, 100, 302])

example {app : AppliedRun} (played : recapturedImage.foldlM (AppliedRun.step rules) {} = some app)
    (cursor : app.applied 2 = 10) (commit : 10 ≤ (app.run.cluster.nodes 2).committed)
    {old : CommitRecord} (recorded : old ∈ app.run.cluster.commits) (fits : 5 ≤ old.entries.length)
    {term : UInt64} (saved : (app.run.snapshotDisk 2 5).termAt 10 = some term)
    {disk : SnapshotRecovery.Disk} (published : SnapshotRecovery.Published (app.run.snapshotDisk 2 5) 10 term disk) :
    let entries := (app.run.cluster.nodes 2).entries
    let apply := fun commands (entry : Entry) => entry.command :: commands
    let restored := (old.entries.take 5).foldl apply []
    ((entries.take 10).drop 5).foldl apply restored = (entries.take 10).foldl apply [] ∧
      disk.recoverSuffix 10 term true = some (entries.drop 10) := by
  have reached := applied_play_reaches recapturedImage .initial played
  have opened := reached.reopen_recaptured_image 2 recorded fits (by rw [cursor]; decide)
    (cursor.symm ▸ commit) (cursor.symm ▸ saved) (cursor.symm ▸ published) [] _
    (fun commands entry => entry.command :: commands) rfl
  exact ⟨by simpa only [cursor] using opened.2.1, by simpa only [cursor] using opened.2.2.1⟩

private def replayImage := installImage ++ List.replicate 8 (AppliedRun.Action.apply 2)

#guard (replayImage.foldlM (AppliedRun.step rules) {}).map (fun app =>
    (app.applied 2, app.history.map fun applied => applied.entry.command)) =
    some (8, [301, 100, 104, 103, 100, 102, 101, 100])

example {app : AppliedRun} (played : installImage.foldlM (AppliedRun.step rules) {} = some app)
    (online : (app.run.cluster.nodes 2).online = true) (advances : app.applied 2 ≤ 8)
    (known : 8 ≤ (app.run.cluster.nodes 2).committed)
    {record : CommitRecord} (recorded : record ∈ app.run.cluster.commits) (fits : 8 ≤ record.entries.length) :
    ∃ after, AppliedRun.Reached rules after ∧ after.applied 2 = 8 ∧
      ∃ entry, record.entries[7]? = some entry ∧ (⟨2, 8, entry⟩ : ApplyRecord) ∈ after.history := by
  have reached := applied_play_reaches installImage .initial played
  obtain ⟨after, replayed, _, cursor, covered⟩ := reached.restore_matches_replay 2 online advances known recorded fits
  exact ⟨after, replayed, cursor, covered 7 (by decide)⟩

private def lastValue : Client.Machine Nat := { initial := 0, write := fun _ command => command }

#guard (play secondHandoff).map (fun run =>
    let schedule := Client.scheduleFrom [⟨7, 8, 301⟩] 0 (run.clientLog rules)
    (schedule, lastValue.executeAll lastValue.initial (schedule.map Client.Scheduled.call))) =
    some ([.write 8 301, .read ⟨7, 8, 301⟩], (301, [.written, .value 301]))

#guard (play secondHandoff).bind (fun run => do
    let write ← run.cluster.proposals.head?
    let entry ← (committedEntries run.cluster.commits)[7]?
    some (write.prior.length, write.entry.command, decide (write.entry = entry))) = some (7, 301, true)

example {run : Run} (played : play secondHandoff = some run)
    (scheduled : Client.Scheduled.write 8 301 ∈ Client.scheduleFrom ([] : List (Client.ReadObservation Nat))
      0 (run.clientLog rules)) :
    ∃ write ∈ run.cluster.proposals, write.prior.length = 7 ∧ write.entry.command = 301 ∧
      (committedEntries run.cluster.commits)[7]? = some write.entry := by
  obtain ⟨write, proposed, index, command, committed, _⟩ :=
    (play_reaches secondHandoff .initial played).scheduled_write_origin scheduled
  have offset : write.prior.length = 7 := by omega
  exact ⟨write, proposed, offset, command, offset ▸ committed⟩

#guard (play secondHandoff).map (fun run =>
    Client.scheduleFrom [⟨9, 8, 301⟩, ⟨7, 8, 301⟩] 0 (run.clientLog rules)) =
    some ([.write 8 301, .read ⟨7, 8, 301⟩, .read ⟨9, 8, 301⟩] : List (Client.Scheduled Nat))

example {replied invoked last : Run} (played : play (sentImage ++ [.append 0]) = some replied)
    (before : Continues rules replied invoked) (reads : List (Client.ReadObservation Nat))
    {left right : Nat}
    (i : left < (Client.scheduleFrom reads 0 (last.clientLog rules)).length)
    (j : right < (Client.scheduleFrom reads 0 (last.clientLog rules)).length)
    {a b : Client.ReadObservation Nat}
    (earlier : (Client.scheduleFrom reads 0 (last.clientLog rules))[left] = .read a)
    (later : (Client.scheduleFrom reads 0 (last.clientLog rules))[right] = .read b)
    (published : a.index ≤ (committedEntries replied.cluster.commits).length)
    (covers : (committedEntries invoked.cluster.commits).length ≤ b.index)
    (ids : a.id < b.id) : left < right := by
  apply (client_schedule_real_time (last := last) (play_reaches _ .initial played) before reads i j)
  · simpa [earlier, Client.Scheduled.index] using published
  · rw [later]
    refine ⟨covers, ?_⟩
    intro read same
    rw [earlier] at same
    exact (Client.Scheduled.read.inj same) ▸ ids

example {run : Run} {app : AppliedRun} (invoked : play firstHandoff = some run)
    (replayed : replayImage.foldlM (AppliedRun.step rules) {} = some app) (continued : Continues rules run app.run)
    (cursor : app.applied 2 = 8) (known : 8 ≤ (app.run.cluster.nodes 2).committed)
    (covered : (committedEntries run.cluster.commits).length ≤ 8)
    (value : 301 = ((app.run.cluster.nodes 2).entries.take 8).foldl (rules.applyClient lastValue) lastValue.initial) :
    Client.Scheduled.read ⟨7, 8, 301⟩ ∈ Client.scheduleFrom [⟨7, 8, 301⟩] 0 (app.run.clientLog rules) := by
  have observed : ReadInHistory rules lastValue app.run ⟨7, 8, 301⟩ :=
    ReadInHistory.of_applied (play_reaches _ .initial invoked) (applied_play_reaches _ .initial replayed)
      continued .here 2 cursor.symm (by decide) covered known value
  exact observed.scheduled (by simp)

#guard (play firstHandoff).map (fun run => (committedEntries run.cluster.commits).length) = some 3

example {call : Run} {app : AppliedRun} (invoked : play firstHandoff = some call)
    (played : replayImage.foldlM (AppliedRun.step rules) {} = some app) (continued : Continues rules call app.run)
    (cursor : app.applied 2 = 8) (earlier : (committedEntries call.cluster.commits).length = 3)
    (known : 8 ≤ (app.run.cluster.nodes 2).committed) :
    let apply := fun commands (entry : Entry) => entry.command :: commands
    ∃ before point, Changing.CommitPoint rules call before point app.run 8 ∧
      ((app.run.cluster.nodes 2).entries.take 8).foldl apply [] =
        ((committedEntries point.cluster.commits).take 8).foldl apply [] := by
  dsimp only
  have atCall := play_reaches firstHandoff .initial invoked
  have atReply := applied_play_reaches replayImage .initial played
  obtain ⟨point, whereRead, value⟩ := atReply.read_point_after_floor atCall continued 2
    (by rw [cursor, earlier]; decide) (by simpa only [cursor] using known) [] (fun commands entry => entry.command :: commands)
  rw [cursor] at whereRead value
  rcases whereRead with ⟨_, same⟩ | ⟨before, found⟩
  · omega
  · exact ⟨before, point, found, value⟩

#guard (play secondHandoff).bind (fun run => do
    let node := run.cluster.nodes 3
    let membership := rules.membership node
    let index := max 7 membership.index
    let view : ReadQuorum.View := ⟨17, node.hard.term, index, true, false, false, node.committed⟩
    let fence ← ReadQuorum.begin view node.hard.term 7 node.committed 0
    let stream : Peer → AppendFlights := fun peer => { leader := 3, follower := peer, term := node.hard.term }
    let check := fun now => ReadQuorum.checkFor membership.configuration 3 now fence stream
    some (membership.index, fence.configuration, check view, check { view with configuration := 8 },
      check { view with applied := 7 })) = some (6, 7, true, false, false)

example {arrived checked : Run} (path : Continues rules arrived checked) {campaign : Campaign}
    (active : (checked.cluster.nodes 3).campaign = some campaign)
    (term : (arrived.cluster.nodes 3).hard.term = (checked.cluster.nodes 3).hard.term)
    (arrivalIndex : (rules.membership (arrived.cluster.nodes 3)).index = 6)
    (sampleIndex : (rules.membership (checked.cluster.nodes 3)).index ≤ 7)
    (tip : 7 ≤ (arrived.cluster.nodes 3).entries.length) (committed : 7 ≤ (arrived.cluster.nodes 3).committed) :
    rules.membership (arrived.cluster.nodes 3) = rules.membership (checked.cluster.nodes 3) :=
  path.read_voters_unchanged 3 active term (by rw [arrivalIndex]; decide) sampleIndex tip committed

example {run : Run} (played : play secondHandoff = some run)
    {entry : Entry} (stored : (run.cluster.nodes 3).entries[6]? = some entry)
    (applied : 6 < (run.cluster.nodes 3).committed) (term : entry.term = (run.cluster.nodes 3).hard.term) :
    ∃ record ∈ run.cluster.commits, record.term = entry.term :=
  (play_reaches secondHandoff .initial played).barrier_commit_term 3 applied stored term

private def replayLeaderImage := installImage ++ List.replicate 8 (AppliedRun.Action.apply 3)

private def noReadFlights (peer : Peer) : AppendFlights := { leader := 3, follower := peer }

example {app : AppliedRun} (played : replayLeaderImage.foldlM (AppliedRun.step rules) {} = some app)
    {view : ReadQuorum.View} (projected : ReadView rules app.run 3 view) (cursor : view.applied = app.applied 3)
    (barrier : ∃ entry, (app.run.cluster.nodes 3).entries[6]? = some entry ∧ entry.term = view.term)
    {fence : ReadQuorum.Fence}
    (began : ReadQuorum.begin view view.term 7 (app.run.cluster.nodes 3).committed 0 = some fence)
    (checked : ReadQuorum.checkFor (rules.membership (app.run.cluster.nodes 3)).configuration
      3 view fence noReadFlights = true) :
    let index := app.applied 3
    let replay := ((app.run.cluster.nodes 3).entries.take index).foldl (rules.applyClient lastValue) lastValue.initial
    let read : Client.ReadObservation Nat := ⟨7, index, replay⟩
    Client.Scheduled.read read ∈ Client.scheduleFrom [read] 0 (app.run.clientLog rules) := by
  dsimp only
  have reached := applied_play_reaches replayLeaderImage .initial played
  have contacts (peer : Peer) : (noReadFlights peer).ContactsAfter fence.sentThrough (fun _ _ => False)
      (fun _ packet => FreshAppendTrace rules app.run app.run 3 peer fence.term packet) := by
    constructor <;> simp [noReadFlights]
  have observed := checked_local_read reached.consensus reached .here .here 3 projected projected cursor
    (fun _ => barrier) began checked contacts .here lastValue 7
  exact observed.scheduled (by simp)

#guard (replayLeaderImage.foldlM (AppliedRun.step rules) {}).bind (fun app => do
    let write ← app.run.cluster.proposals.head?
    let entry ← (app.run.cluster.nodes 3).entries[7]?
    some (write.leader, write.prior.length, app.applied 3, decide (entry = write.entry))) = some (3, 7, 8, true)

example {app : AppliedRun} (played : replayLeaderImage.foldlM (AppliedRun.step rules) {} = some app)
    {write : Proposal} (submitted : write ∈ app.run.cluster.proposals) (owner : write.leader = 3)
    (slot : write.prior.length = 7) (applied : app.applied 3 = 8)
    (committed : 8 ≤ (app.run.cluster.nodes 3).committed) {entry : Entry}
    (stored : (app.run.cluster.nodes 3).entries[7]? = some entry) (term : entry.term = write.entry.term) :
    ∃ record ∈ app.run.cluster.commits, record.entries[7]? = some write.entry := by
  have reached := applied_play_reaches replayLeaderImage .initial played
  obtain ⟨record, recorded, present⟩ := reached.completed_proposal submitted
    (by rw [owner, slot, applied]; decide) (by rw [owner, slot]; omega) (by simpa [owner, slot] using stored) term
  exact ⟨record, recorded, by simpa [slot] using present⟩

example {call : Run} {app : AppliedRun} (invoked : play firstHandoff = some call)
    (played : replayLeaderImage.foldlM (AppliedRun.step rules) {} = some app)
    (interval : Continues rules call app.run) {write : Proposal} (fresh : write ∉ call.cluster.proposals)
    (submitted : write ∈ app.run.cluster.proposals) (owner : write.leader = 3)
    (slot : write.prior.length = 7) (applied : app.applied 3 = 8)
    (committed : 8 ≤ (app.run.cluster.nodes 3).committed) {entry : Entry}
    (stored : (app.run.cluster.nodes 3).entries[7]? = some entry) (term : entry.term = write.entry.term)
    (command : write.entry.command = 301) :
    Client.Scheduled.write 8 301 ∈ Client.scheduleFrom ([] : List (Client.ReadObservation Nat))
      0 (app.run.clientLog rules) ∧ (committedEntries call.cluster.commits).length < 8 ∧
      8 ≤ (committedEntries app.run.cluster.commits).length := by
  have atCall := play_reaches firstHandoff .initial invoked
  have atReply := applied_play_reaches replayLeaderImage .initial played
  have result := atReply.completed_write_in_schedule atCall interval .here fresh submitted
    (by rw [owner, slot, applied]; decide) (by rw [owner, slot]; omega)
    (by simpa [owner, slot] using stored) term (by rw [command]; rfl) ([] : List (Client.ReadObservation Nat))
  simpa [slot, command] using result

private def failedAppendApply : List Event := sentImage ++ [.append 0, .drop 0, .crash 2]

#guard (play failedAppendApply).map (fun run =>
    ((run.cluster.nodes 2).online, (run.cluster.nodes 2).committed, (run.cluster.nodes 2).entries[7]?.map Entry.command,
      run.cluster.network[0]?.any (fun | .append _ => true | _ => false))) = some (false, 0, some 301, true)

#guard (play (failedAppendApply ++ [.restart 2, .send 3 2 8 0, .append 0])).map (fun run =>
    ((run.cluster.nodes 2).online, (run.cluster.nodes 2).committed, (run.cluster.nodes 2).entries[7]?.map Entry.command)) =
    some (true, 8, some 301)

#guard (play (failedAppendApply ++ [.restart 2, .append 0, .drop 0])).map (fun run =>
    ((run.cluster.nodes 2).committed, (run.cluster.nodes 2).entries[7]?.map Entry.command,
      run.cluster.network[0]?.any (fun | .append _ => true | _ => false))) = some (8, some 301, true)

example {run : Run} (played : play failedAppendApply = some run) {append : Append}
    (queued : run.cluster.network[0]? = some (.append append)) (target : append.recipient = 2)
    (offline : (run.cluster.nodes 2).online = false) (current : (run.cluster.nodes 2).hard.term = append.term)
    (start : append.request.prevIndex = 0) (emptyTerm : append.request.prevTerm = 0)
    (image : append.request.entries <+: (run.cluster.nodes 2).entries) (size : append.request.entries.length = 8)
    (known : (run.cluster.nodes 2).committed ≤ 8) (advertised : 8 ≤ append.request.leaderCommit) :
    ∃ after, Reached rules after ∧ after.cluster.network = run.cluster.network ∧
      (after.cluster.nodes 2).entries = (run.cluster.nodes 2).entries ∧ (after.cluster.nodes 2).committed = 8 := by
  have reached := play_reaches failedAppendApply .initial played
  obtain ⟨after, continued, network, _, disk, commit⟩ := Continues.reopen_image_from_queue (rules := rules) queued
    (target.symm ▸ offline) (target.symm ▸ current) start emptyTerm (target.symm ▸ image)
    (by rw [target, size]; exact known) (size.symm ▸ advertised)
  exact ⟨after, continued.reached reached, network, by simpa [target] using disk, by simpa [target, size] using commit⟩

#guard (play (firstJoint ++ [.configure 1 104 .finish])).isNone

end QuorumKit.ClusterHistory.Changing
