import QuorumKit.Raft.History.Application.ChangingApplication
import QuorumKit.Raft.History.Snapshot.SnapshotVoters

/-!
# Reopen a committed image after voter changes

Use the recorded commit to describe the image. The full logical log
stands for the history behind an older image and its physical suffix.
Recovery only reads the physical suffix. The proof also uses the
logical log to compare what was committed before and after publication.
-/

namespace QuorumKit.Raft.History.Changing

/-- The part of a replica's logical log still on disk. -/
def Run.snapshotDisk (run : Run) (peer : Peer) (base : Nat) : SnapshotRecovery.Disk :=
  ⟨base, (run.cluster.nodes peer).entries.drop base⟩

private theorem Run.snapshotDisk_term {run : Run} {base offset : Nat} (peer : Peer) (advances : base < offset + 1) :
    (run.snapshotDisk peer base).termAt (offset + 1) = ((run.cluster.nodes peer).entries[offset]?).map Entry.term := by
  simp only [Run.snapshotDisk, SnapshotRecovery.Disk.termAt, ite_eq_left advances, List.getElem?_drop]
  congr 2
  omega

private theorem Run.snapshotDisk_suffix {run : Run} {base index : Nat} (peer : Peer) (advances : base ≤ index) :
    (run.snapshotDisk peer base).suffix index = (run.cluster.nodes peer).entries.drop index := by
  simp [Run.snapshotDisk, SnapshotRecovery.Disk.suffix, Nat.add_sub_of_le advances]

/-- The published image and the recovered suffix still cover the
receiver's known commit. Matching terms at the boundary rebuild the
receiver's entire logical log. This is a single install in a reached
history and includes every modeled cut after publication. -/
theorem Reached.reopen_snapshot {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) (peer : Peer) {base offset : Nat}
    (advances : base < offset + 1) (beforeImage : (run.cluster.nodes peer).committed ≤ offset + 1)
    {last : Entry} (boundary : record.entries[offset]? = some last) {after : SnapshotRecovery.Disk}
    (published : SnapshotRecovery.Published (run.snapshotDisk peer base) (offset + 1) last.term after) :
    ∃ suffix, after.recoverSuffix (offset + 1) last.term true = some suffix ∧
      (record.entries.take (offset + 1) ++ suffix).take (run.cluster.nodes peer).committed =
        (run.cluster.nodes peer).entries.take (run.cluster.nodes peer).committed ∧
      ((run.snapshotDisk peer base).termAt (offset + 1) = some last.term →
        record.entries.take (offset + 1) ++ suffix = (run.cluster.nodes peer).entries) := by
  have imageFits := Nat.succ_le_of_lt (List.getElem?_eq_some_iff.mp boundary).1
  have old := reached.known_commit_matches_record recorded peer (Nat.le_refl _) (Nat.le_trans beforeImage imageFits)
  refine ⟨_, published.recover advances, ?_, ?_⟩
  · rw [List.take_append_of_le_length (by simpa only [List.length_take_of_le imageFits] using beforeImage),
      List.take_take, Nat.min_eq_left beforeImage, ← old]
  · intro matchTerm
    obtain ⟨entry, stored, term⟩ := Option.map_eq_some_iff.mp ((run.snapshotDisk_term peer advances).symm ▸ matchTerm)

    -- The local term matches the image boundary. Recover the command at that position too
    -- before joining the image to the suffix.
    have common := ((reached.commit_matches_disk recorded peer) offset last entry boundary stored term.symm).2
    rw [SnapshotRecovery.Disk.installedSuffix, ite_eq_left matchTerm, run.snapshotDisk_suffix peer (Nat.le_of_lt advances),
      common, List.take_append_drop]

/-- Save the voters through the last entry in the image. Its index is
the last applied index, even when a configuration entry predates it. -/
def Rules.snapshotMembership (rules : Rules) (entries : List Entry) : Membership :=
  ⟨entries.length, (rules.membership { entries }).configuration⟩

private theorem Rules.recover_snapshot_configuration (rules : Rules) (image suffix : List Entry) :
    (MembershipLog.recover (rules.snapshotMembership image)
      (suffix.map fun entry => (rules.decode entry.command).configuration)).configuration =
      (rules.membership { entries := image ++ suffix }).configuration := by
  let decode := fun entry : Entry => (rules.decode entry.command).configuration
  change (MembershipLog.recover (rules.snapshotMembership image) (suffix.map decode)).configuration =
    (MembershipLog.recover rules.base ((image ++ suffix).map decode)).configuration
  rw [List.map_append, MembershipLog.recover_append, List.length_map]
  simp only [Rules.snapshotMembership, Rules.base, Nat.zero_add, MembershipLog.recover, Rules.membership,
    Rules.slots, decode]
  cases MembershipLog.latest image.length (suffix.map decode) <;> rfl

/-- A local capture can lag behind the commit. The image comes from
ordered apply and its term comes from the local log. Every publication
cut recovers the same physical suffix and the same active voters. -/
theorem AppliedRun.Reached.reopen_captured_image {rules : Rules} {app : AppliedRun}
    (reached : Reached rules app) (peer : Peer) {base : Nat} (advances : base < app.applied peer)
    (known : app.applied peer ≤ (app.run.cluster.nodes peer).committed) {term : UInt64}
    (saved : (app.run.snapshotDisk peer base).termAt (app.applied peer) = some term) {disk : SnapshotRecovery.Disk}
    (published : SnapshotRecovery.Published (app.run.snapshotDisk peer base) (app.applied peer) term disk) :
    let index := app.applied peer
    let node := app.run.cluster.nodes peer
    let suffix := (app.run.snapshotDisk peer index).entries
    ∃ record ∈ app.run.cluster.commits, index ≤ record.entries.length ∧
      record.entries.take index ++ suffix = node.entries ∧
      disk.recoverSuffix index term true = some suffix ∧
      (disk.recoverVoters (fun entry => (rules.decode entry.command).configuration)
        (rules.snapshotMembership (record.entries.take index)) term true).map Membership.configuration =
        some (rules.membership node).configuration := by
  dsimp only
  obtain ⟨record, recorded, fits, _⟩ := reached.capture_prefix peer (by omega)
  have same := reached.consensus.known_commit_matches_record recorded peer known fits
  have rebuild :
      record.entries.take (app.applied peer) ++ (app.run.cluster.nodes peer).entries.drop (app.applied peer) =
        (app.run.cluster.nodes peer).entries := by
    rw [← same, List.take_append_drop]
  have suffix := published.recover advances
  rw [SnapshotRecovery.Disk.installedSuffix, ite_eq_left saved,
    app.run.snapshotDisk_suffix peer (Nat.le_of_lt advances)] at suffix
  refine ⟨record, recorded, fits, rebuild, suffix, ?_⟩
  have imageIndex : (rules.snapshotMembership (record.entries.take (app.applied peer))).index = app.applied peer :=
    List.length_take_of_le fits
  simp only [SnapshotRecovery.Disk.recoverVoters, imageIndex, suffix, Option.map_some, Option.some.injEq]
  rw [rules.recover_snapshot_configuration, rebuild]
  rfl

/-- A matching image keeps the receiver's active voters. The image
covers any configuration at or below its boundary. Reopen can still
find a newer configuration in the suffix. -/
theorem Reached.reopen_matching_snapshot_voters {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) (peer : Peer) {base offset : Nat}
    (advances : base < offset + 1) (beforeImage : (run.cluster.nodes peer).committed ≤ offset + 1)
    {last : Entry} (boundary : record.entries[offset]? = some last) {after : SnapshotRecovery.Disk}
    (published : SnapshotRecovery.Published (run.snapshotDisk peer base) (offset + 1) last.term after)
    (matchTerm : (run.snapshotDisk peer base).termAt (offset + 1) = some last.term) :
    (after.recoverVoters (fun entry => (rules.decode entry.command).configuration)
      (rules.snapshotMembership (record.entries.take (offset + 1))) last.term true).map Membership.configuration =
      some (rules.membership (run.cluster.nodes peer)).configuration := by
  have imageFits := Nat.succ_le_of_lt (List.getElem?_eq_some_iff.mp boundary).1
  obtain ⟨suffix, same, _, rebuild⟩ := reached.reopen_snapshot recorded peer advances beforeImage boundary published
  let image := record.entries.take (offset + 1)
  let decode := fun entry : Entry => (rules.decode entry.command).configuration
  have index : (rules.snapshotMembership image).index = offset + 1 := List.length_take_of_le imageFits
  change (after.recoverVoters decode (rules.snapshotMembership image) last.term true).map Membership.configuration = _
  simp only [SnapshotRecovery.Disk.recoverVoters, index, same, Option.map_some, Option.some.injEq]
  exact (rules.recover_snapshot_configuration image suffix).trans
    (congrArg (fun entries => (rules.membership { entries }).configuration) (rebuild matchTerm))

/-- With the image expanded into entries, reopen gives the same log
and commit index as accepting the entire image in one append from
index zero. The append is a proof step. No image bytes move this way. -/
theorem Reached.reopen_snapshot_matches_append {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) (peer : Peer) {base offset : Nat}
    (advances : base < offset + 1) (beforeImage : (run.cluster.nodes peer).committed ≤ offset + 1)
    {advertised : Nat} (covers : offset + 1 ≤ advertised)
    {last : Entry} (boundary : record.entries[offset]? = some last) {after : SnapshotRecovery.Disk}
    (published : SnapshotRecovery.Published (run.snapshotDisk peer base) (offset + 1) last.term after) :
    let node := run.cluster.nodes peer
    let image := record.entries.take (offset + 1)
    ∃ suffix, after.recoverSuffix (offset + 1) last.term true = some suffix ∧
      appendLog Entry.term node.log { prevIndex := 0, prevTerm := 0, entries := image, leaderCommit := advertised } =
        some { node.log with entries := image ++ suffix, committed := offset + 1 } := by
  let node := run.cluster.nodes peer
  let image := record.entries.take (offset + 1)
  have fits := Nat.succ_le_of_lt (List.getElem?_eq_some_iff.mp boundary).1
  have length : image.length = offset + 1 := List.length_take_of_le fits
  have lastInImage : image[offset]? = some last := by simpa [image, List.getElem?_take] using boundary
  have known : node.committed ≤ offset + 1 := beforeImage
  let suffix := (run.snapshotDisk peer base).installedSuffix (offset + 1) last.term
  have appended : mergeSuffix Entry.term node.committed node.entries image = some (image ++ suffix) := by
    by_cases matched : (run.snapshotDisk peer base).termAt (offset + 1) = some last.term
    · obtain ⟨entry, stored, term⟩ := Option.map_eq_some_iff.mp ((run.snapshotDisk_term peer advances).symm ▸ matched)
      have same : image = node.entries.take (offset + 1) :=
        ((reached.commit_matches_disk recorded peer) offset last entry boundary stored term.symm).2
      have alreadyThere : image <+: node.entries := by
        rw [same]
        exact List.take_prefix _ _
      dsimp only [suffix]
      rw [mergeSuffix_keeps_prefix Entry.term _ alreadyThere, SnapshotRecovery.Disk.installedSuffix,
        ite_eq_left matched, run.snapshotDisk_suffix peer (Nat.le_of_lt advances), same, List.take_append_drop]
    · have different : ¬ image <+: node.entries := by
        intro present
        have lastAt := (List.prefix_iff_getElem?.mp present offset (by rw [length]; omega)).trans
          (congrArg some (List.getElem?_eq_some_iff.mp lastInImage).2)
        exact matched (by rw [run.snapshotDisk_term peer advances, lastAt]; rfl)
      have shared : TermsIdentify Entry.term node.entries image := by
        intro slot localEntry remote stored copied term
        have original : record.entries[slot]? = some remote := by
          simp [image, List.getElem?_take] at copied
          exact copied.2
        exact ((reached.commit_matches_disk recorded peer) slot remote localEntry original stored term.symm).1.symm
      have kept := reached.known_commit_matches_record recorded peer (Nat.le_refl _) (Nat.le_trans known fits)
      have common : node.entries.take node.committed = image.take node.committed := by
        simpa [image, List.take_take, Nat.min_eq_left known] using kept
      have commitFits : node.committed ≤ image.length := length.symm ▸ known
      simp [suffix, SnapshotRecovery.Disk.installedSuffix, matched,
        mergeSuffix_replaces_at_conflict Entry.term commitFits common shared different]

  refine ⟨suffix, published.recover advances, ?_⟩
  change appendLog Entry.term node.log { prevIndex := 0, prevTerm := 0, entries := image, leaderCommit := advertised } =
    some { node.log with entries := image ++ suffix, committed := offset + 1 }
  simp [appendLog, Node.log, commandLog, termAt, mergeAfter, length, Nat.min_eq_right covers, Nat.max_eq_right known, appended]

/-- An image install represented by a current append in the queue ends
at a reached state. Later votes and commits can use its expanded log.
The caller pairs the image with the queued append. -/
theorem Reached.deliver_snapshot_as_append {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) {append : Append} {slot base offset advertised : Nat}
    (queued : run.cluster.network[slot]? = some (.append append))
    (whole : append.request = {
      prevIndex := 0
      prevTerm := 0
      entries := record.entries.take (offset + 1)
      leaderCommit := advertised })
    (covers : offset + 1 ≤ advertised) (advances : base < offset + 1)
    (beforeImage : (run.cluster.nodes append.recipient).committed ≤ offset + 1)
    (online : (run.cluster.nodes append.recipient).online = true)
    (current : (run.cluster.nodes append.recipient).hard.term ≤ append.term)
    {last : Entry} (boundary : record.entries[offset]? = some last) {disk : SnapshotRecovery.Disk}
    (published : SnapshotRecovery.Published (run.snapshotDisk append.recipient base) (offset + 1) last.term disk) :
    ∃ after suffix, Continues rules run after ∧
      disk.recoverSuffix (offset + 1) last.term true = some suffix ∧
      (after.cluster.nodes append.recipient).entries = record.entries.take (offset + 1) ++ suffix ∧
      (after.cluster.nodes append.recipient).committed = offset + 1 ∧
      (after.cluster.nodes append.recipient).online = true ∧
      after.cluster.network[0]? = some (.acknowledged append) := by
  obtain ⟨suffix, recovered, merge⟩ := reached.reopen_snapshot_matches_append recorded append.recipient
    advances beforeImage covers boundary published
  rw [← whole] at merge
  obtain ⟨edit, accepted, log⟩ := Node.receiveAppend_uses_merge current merge
  let after : Run := { run with cluster := run.cluster.handleAppend append }
  have taken : step rules run (.append slot) = some after := by
    simp [step, History.step, queued, online, after]
  refine ⟨after, suffix, .next .here (.append slot) taken, recovered, ?_, ?_, ?_, ?_⟩
  · simpa [after, Cluster.handleAppend, Cluster.update, Node.log, commandLog] using congrArg LogView.entries log
  · simpa [after, Cluster.handleAppend, Cluster.update, Node.log] using congrArg LogView.committed log
  · simpa [after, Cluster.handleAppend, Cluster.update, Node.receiveAppend, accepted] using online
  · simp [after, Cluster.handleAppend, accepted]

/-- A current leader can send a committed image as a logical append. The
commit comparison ties the previously captured prefix to the sender's
log at send time. Reopen then continues the same history at the receiver. -/
theorem Reached.install_committed_image {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) {sender recipient : Peer}
    {voters campaign} {won : elected voters campaign = true}
    (leading : (run.replica rules sender).role = .leader voters campaign won)
    (sending : (run.cluster.nodes sender).online = true) (receiving : (run.cluster.nodes recipient).online = true)
    (other : sender ≠ recipient) {base offset : Nat} (advances : base < offset + 1)
    (advertised : offset + 1 ≤ (run.cluster.nodes sender).committed)
    (beforeImage : (run.cluster.nodes recipient).committed ≤ offset + 1)
    (current : (run.cluster.nodes recipient).hard.term ≤ (run.cluster.nodes sender).hard.term)
    {last : Entry} (boundary : record.entries[offset]? = some last) {disk : SnapshotRecovery.Disk}
    (published : SnapshotRecovery.Published (run.snapshotDisk recipient base) (offset + 1) last.term disk) :
    let image := rules.snapshotMembership (record.entries.take (offset + 1))
    ∃ after suffix, Continues rules run after ∧
      disk.recoverSuffix (offset + 1) last.term true = some suffix ∧
      (after.cluster.nodes recipient).entries = record.entries.take (offset + 1) ++ suffix ∧
      (after.cluster.nodes recipient).committed = offset + 1 ∧
      (after.cluster.nodes recipient).online = true ∧
      after.snapshotDisk recipient image.index = ⟨offset + 1, suffix⟩ ∧
      (disk.recoverVoters (fun entry => (rules.decode entry.command).configuration) image last.term true).map
        Membership.configuration = some (rules.membership (after.cluster.nodes recipient)).configuration := by
  let node := run.cluster.nodes sender
  let append : Append := { sender, recipient, term := node.hard.term, request := {
    prevIndex := 0
    prevTerm := 0
    entries := node.entries.take (offset + 1)
    leaderCommit := node.committed } }
  let queued : Run := { run with cluster := { run.cluster with network := .append append :: run.cluster.network } }
  have sent : step rules run (.send sender recipient 0 (offset + 1)) = some queued :=
    Run.send_prefix _ leading sending other
  have flight : Continues rules run queued := .next .here _ sent
  have length := (List.getElem?_eq_some_iff.mp boundary).1
  have samePrefix := reached.known_commit_matches_record recorded sender advertised (Nat.succ_le_of_lt length)
  have request : append.request = {
    prevIndex := 0
    prevTerm := 0
    entries := record.entries.take (offset + 1)
    leaderCommit := node.committed } := by simp [append, node, samePrefix]
  obtain ⟨after, suffix, delivered, recovered, entries, committed, online, _⟩ :=
    (flight.reached reached).deliver_snapshot_as_append (show record ∈ queued.cluster.commits from recorded)
      (show queued.cluster.network[0]? = some (.append append) from rfl)
      request advertised advances beforeImage receiving current boundary published

  -- The image includes the boundary entry. Convert its list offset to the index that names
  -- the snapshot.
  let image := record.entries.take (offset + 1)
  have index : (rules.snapshotMembership image).index = offset + 1 := List.length_take_of_le (Nat.succ_le_of_lt length)
  refine ⟨after, suffix, flight.trans delivered, recovered, entries, committed, online, ?_, ?_⟩
  · change after.snapshotDisk recipient (rules.snapshotMembership image).index = _
    change (after.cluster.nodes recipient).entries = image ++ suffix at entries
    rw [Run.snapshotDisk, index, entries, List.drop_left' (List.length_take_of_le (Nat.succ_le_of_lt length))]
  · change (disk.recoverVoters _ (rules.snapshotMembership image) last.term true).map Membership.configuration = _
    rw [SnapshotRecovery.Disk.recoverVoters, index, recovered]
    exact congrArg some ((rules.recover_snapshot_configuration image suffix).trans
      (congrArg (fun log => (rules.membership { entries := log }).configuration) entries.symm))

/-- Project a published image into the application history. The
receiver's cursor can move to the image without new host apply calls.
In the comparison history, replay fills in each slot of that image. -/
theorem AppliedRun.Reached.install_and_replay_image {rules : Rules} {app : AppliedRun} (reached : Reached rules app)
    {record : CommitRecord} (recorded : record ∈ app.run.cluster.commits) {sender recipient : Peer}
    {voters campaign} {won : elected voters campaign = true}
    (leading : (app.run.replica rules sender).role = .leader voters campaign won)
    (sending : (app.run.cluster.nodes sender).online = true) (receiving : (app.run.cluster.nodes recipient).online = true)
    (other : sender ≠ recipient) {base offset : Nat} (advances : base < offset + 1)
    (advertised : offset + 1 ≤ (app.run.cluster.nodes sender).committed)
    (beforeImage : (app.run.cluster.nodes recipient).committed ≤ offset + 1)
    (cursor : app.applied recipient ≤ offset + 1)
    (current : (app.run.cluster.nodes recipient).hard.term ≤ (app.run.cluster.nodes sender).hard.term)
    {last : Entry} (boundary : record.entries[offset]? = some last) {disk : SnapshotRecovery.Disk}
    (published : SnapshotRecovery.Published (app.run.snapshotDisk recipient base) (offset + 1) last.term disk) :
    ∃ after suffix, Reached rules after ∧ Continues rules app.run after.run ∧
      (after.run.cluster.nodes recipient).committed = offset + 1 ∧ after.applied recipient = offset + 1 ∧
      disk.recoverSuffix (offset + 1) last.term true = some suffix ∧
      after.run.snapshotDisk recipient (offset + 1) = ⟨offset + 1, suffix⟩ ∧
      ∀ slot < offset + 1, ∃ entry, record.entries[slot]? = some entry ∧
        (⟨recipient, slot + 1, entry⟩ : ApplyRecord) ∈ after.history := by
  obtain ⟨run, suffix, continued, recovered, _, commit, online, view, _⟩ := reached.consensus.install_committed_image
    recorded leading sending receiving other advances advertised beforeImage current boundary published
  obtain ⟨before, followed, projected, _, cursors⟩ := reached.follow_consensus continued
  have fits := Nat.succ_le_of_lt (List.getElem?_eq_some_iff.mp boundary).1
  obtain ⟨after, replayed, same, applied, covered⟩ := followed.restore_matches_replay recipient (projected.symm ▸ online)
    (Nat.le_trans (cursors recipient) cursor) (projected.symm ▸ (commit ▸ Nat.le_refl _))
    (projected.symm ▸ continued.keeps_commits recorded) fits
  have consensus := same.trans projected
  have index : (rules.snapshotMembership (record.entries.take (offset + 1))).index = offset + 1 :=
    List.length_take_of_le fits
  rw [index] at view
  exact ⟨after, suffix, replayed, consensus.symm ▸ continued, consensus.symm ▸ commit, applied, recovered,
    consensus.symm ▸ view, covered⟩

/-- A stopped replica can relearn the image index from the matching
logical append. Reopen keeps the disk entries and uses their prefix
through the image index as committed. No acknowledgment is counted.
The append and its reply are steps in the comparison history only. -/
theorem Continues.reopen_image_from_queue {rules : Rules} {run : Run} {append : Append} {slot : Nat}
    (queued : run.cluster.network[slot]? = some (.append append))
    (offline : (run.cluster.nodes append.recipient).online = false)
    (current : (run.cluster.nodes append.recipient).hard.term = append.term)
    (start : append.request.prevIndex = 0) (emptyTerm : append.request.prevTerm = 0)
    (image : append.request.entries <+: (run.cluster.nodes append.recipient).entries)
    (known : (run.cluster.nodes append.recipient).committed ≤ append.request.entries.length)
    (advertised : append.request.entries.length ≤ append.request.leaderCommit) :
    ∃ after, Continues rules run after ∧ after.cluster.network = run.cluster.network ∧
      (after.cluster.nodes append.recipient).online = true ∧
      (after.cluster.nodes append.recipient).entries = (run.cluster.nodes append.recipient).entries ∧
      (after.cluster.nodes append.recipient).committed = append.request.entries.length := by
  let node := run.cluster.nodes append.recipient
  let reopened : Node := { node with online := true }
  let booted : Run := { run with cluster := run.cluster.update append.recipient reopened }
  have restart : step rules run (.restart append.recipient) = some booted := by
    simp [step, History.step, offline, booted, reopened, node]
  have saved : booted.cluster.nodes append.recipient = reopened := by simp [booted, Cluster.update]
  have merge : appendLog Entry.term reopened.log append.request =
      some { reopened.log with committed := append.request.entries.length } := by
    have kept := mergeSuffix_keeps_prefix Entry.term node.committed image
    simp [appendLog, Node.log, commandLog, termAt, mergeAfter, reopened, node, start, emptyTerm, kept,
      Nat.min_eq_right advertised, Nat.max_eq_right known]
  have active : reopened.hard.term ≤ append.term := by
    rw [show reopened.hard.term = append.term from current]
    exact UInt64.le_refl _
  obtain ⟨edit, accepted, log⟩ := Node.receiveAppend_uses_merge active merge
  let replayed : Run := { booted with cluster := booted.cluster.handleAppend append }
  have received : step rules booted (.append slot) = some replayed := by
    simp [step, History.step, show booted.cluster.network[slot]? = _ from queued, saved, reopened, replayed]
  let after : Run := { replayed with cluster := { replayed.cluster with network := run.cluster.network } }
  have dropped : step rules replayed (.drop 0) = some after := by
    simp [step, History.step, replayed, Cluster.handleAppend, accepted, after, booted, Cluster.update]
  have restored : after.cluster.nodes append.recipient = reopened.receiveAppend append := by
    simp [after, replayed, Cluster.handleAppend, Cluster.update, saved]
  refine ⟨after, .next (.next (.next .here _ restart) _ received) _ dropped, rfl, ?_, ?_, ?_⟩
  · simp [restored, Node.receiveAppend, accepted, reopened]
  · simpa [restored, Node.log, commandLog, reopened] using congrArg LogView.entries log
  · simpa [restored, Node.log] using congrArg LogView.committed log

/-- If loading the image restores the state of its committed prefix,
applying the later committed suffix gives the same state as full
replay. The host's decoder and apply function are premises. -/
theorem Reached.replay_after_image {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (recorded : record ∈ run.cluster.commits) (peer : Peer) {image through : Nat}
    (advances : image ≤ through) (committed : through ≤ (run.cluster.nodes peer).committed)
    (fits : image ≤ record.entries.length) (initial restored : α) (apply : α → Entry → α)
    (loaded : restored = (record.entries.take image).foldl apply initial) :
    let log := (run.cluster.nodes peer).entries.take through
    (log.drop image).foldl apply restored = log.foldl apply initial := by
  let entries := (run.cluster.nodes peer).entries
  have shared := reached.known_commit_matches_record recorded peer (Nat.le_trans advances committed) fits

  -- Taking the shorter prefix twice gives the same image. This lets us compare the snapshot
  -- with the log through the later commit.
  have cut : (entries.take through).take image = entries.take image := by
    rw [List.take_take, Nat.min_eq_left advances]
  change ((entries.take through).drop image).foldl apply restored = _
  rw [loaded, ← shared, ← cut, ← List.foldl_append, List.take_append_drop]

/-- A second capture can start from the first image and the entries
applied since it was loaded. The new image has the voters and state of
full replay through the new cursor. Reopen uses the physical suffix
above that cursor and keeps the active voters. -/
theorem AppliedRun.Reached.reopen_recaptured_image {rules : Rules} {app : AppliedRun}
    (reached : Reached rules app) (peer : Peer) {old : CommitRecord} (recorded : old ∈ app.run.cluster.commits)
    {base : Nat} (oldFits : base ≤ old.entries.length) (advances : base < app.applied peer)
    (known : app.applied peer ≤ (app.run.cluster.nodes peer).committed) {term : UInt64}
    (saved : (app.run.snapshotDisk peer base).termAt (app.applied peer) = some term) {disk : SnapshotRecovery.Disk}
    (published : SnapshotRecovery.Published (app.run.snapshotDisk peer base) (app.applied peer) term disk)
    (initial restored : α) (apply : α → Entry → α) (loaded : restored = (old.entries.take base).foldl apply initial) :
    let index := app.applied peer
    let node := app.run.cluster.nodes peer
    let delta := (node.entries.take index).drop base
    let decode := fun entry => (rules.decode entry.command).configuration
    let image := MembershipLog.snapshotAt (rules.snapshotMembership (old.entries.take base))
      (delta.map decode) delta.length
    image = rules.snapshotMembership (node.entries.take index) ∧
      delta.foldl apply restored = (node.entries.take index).foldl apply initial ∧
      disk.recoverSuffix index term true = some (node.entries.drop index) ∧
      (disk.recoverVoters decode image term true).map Membership.configuration =
        some (rules.membership node).configuration := by
  dsimp only
  let index := app.applied peer
  let entries := (app.run.cluster.nodes peer).entries
  let earlier := old.entries.take base
  let delta := (entries.take index).drop base
  have prefixAtBase := reached.consensus.known_commit_matches_record recorded peer
    (Nat.le_trans (Nat.le_of_lt advances) known) oldFits
  have cut : (entries.take index).take base = entries.take base := by
    rw [List.take_take, Nat.min_eq_left (Nat.le_of_lt advances)]
  have combine : earlier ++ delta = entries.take index := by
    dsimp only [earlier, delta]
    rw [← prefixAtBase, ← cut, List.take_append_drop]
  let slots := delta.map fun entry => (rules.decode entry.command).configuration
  have allSlots : slots.take delta.length = slots :=
    List.take_of_length_le (by simp [slots])
  have imageEq : MembershipLog.snapshotAt (rules.snapshotMembership earlier) slots delta.length =
      rules.snapshotMembership (entries.take index) := by
    rw [← combine]
    simp only [MembershipLog.snapshotAt, Rules.snapshotMembership, List.length_append, allSlots]
    exact congrArg (Membership.mk (earlier.length + delta.length))
      (rules.recover_snapshot_configuration earlier delta)
  obtain ⟨record, recent, fits, _, recovered, voters⟩ := reached.reopen_captured_image peer advances known saved published
  have same := reached.consensus.known_commit_matches_record recent peer known fits
  refine ⟨imageEq, ?_, recovered, ?_⟩
  · change delta.foldl apply restored = _
    rw [loaded, ← List.foldl_append, combine]
  · rw [imageEq, same]
    exact voters

end QuorumKit.Raft.History.Changing
