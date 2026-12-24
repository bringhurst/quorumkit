import HistoryTests.Handoff

namespace QuorumKit.ClusterHistory.Changing.Examples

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

end QuorumKit.ClusterHistory.Changing.Examples
