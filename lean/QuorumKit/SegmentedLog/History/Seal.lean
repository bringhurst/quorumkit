import QuorumKit.SegmentedLog.History.Active
import QuorumKit.SegmentedLog.Seal

/-!
# Can a late ACK put a receipt past the seal?

C sends a report, restarts, then gets an old append. Its fence still
holds. Each ACK C has ever sent fits in the report. Apply that fact to
the disk whose prefix the metadata group chose.

Fix the writer's sequence through the end of the run. Keep every send
on the tape so that the network can delay, copy or lose any message.
A disk can recover either complete image of an interrupted save. No
message can escape from an image until the host has saved it.
-/

namespace QuorumKit.SegmentedLog.History

variable {Value : Type} {segment : Segment} {peer : Nat} {issued : List Value}
  {disk : Disk segment peer Value} {acks : List Ack} {reports : List (Report Value)}

/-- One disk starts empty under its own ID. A new disk cannot pick up
this history by taking the old address. -/
inductive Run (issued : List Value) : Disk segment peer Value → List Ack → List (Report Value) → Prop where
  | start : Run issued {} [] []
  | stage {disk sentAcks sentReports next sender frame} (before : Run issued disk sentAcks sentReports)
      (sent : issued[frame.index]? = some frame.record) (applied : disk.stage sender frame = some next) :
      Run issued next sentAcks sentReports
  | flush {disk sentAcks sentReports} (before : Run issued disk sentAcks sentReports) :
      Run issued disk.flush sentAcks sentReports
  | batch {disk sentAcks sentReports} (before : Run issued disk sentAcks sentReports) (count : Nat) :
      Run issued (disk.flushBatch count) sentAcks sentReports
  | restart {disk sentAcks sentReports} (before : Run issued disk sentAcks sentReports) :
      Run issued disk.recover sentAcks sentReports
  | ack {disk sentAcks sentReports} (before : Run issued disk sentAcks sentReports) :
      Run issued disk (disk.ack :: sentAcks) sentReports
  | freeze {disk sentAcks sentReports next reply request} (before : Run issued disk sentAcks sentReports)
      (applied : disk.freeze request = some (next, reply)) : Run issued next sentAcks (reply :: sentReports)

private structure Sound (issued : List Value) (disk : Disk segment peer Value) (acks : List Ack)
    (reports : List (Report Value)) : Prop where
  saved : disk.saved <+: issued
  staged : disk.flush.saved <+: issued
  ack : ∀ ack ∈ acks, ack.count ≤ disk.saved.length
  report : ∀ report ∈ reports, disk.fenced ∧ disk.pending = [] ∧ report.records = disk.saved

private theorem Sound.flush (safe : Sound issued disk acks reports) :
    Sound issued disk.flush acks reports := by
  refine ⟨safe.staged, by simpa [Disk.flush] using safe.staged, ?_, ?_⟩
  · intro ack ackSent
    exact Nat.le_trans (safe.ack ack ackSent) (by simp [Disk.flush])
  · intro report reportSent
    obtain ⟨closed, empty, same⟩ := safe.report report reportSent
    exact ⟨closed, rfl, by simp [same, Disk.flush, empty]⟩

private theorem Run.sound (run : Run issued disk acks reports) : Sound issued disk acks reports := by
  induction run with
  | start => constructor <;> simp [Disk.flush]
  | stage _ sent applied prior =>
    obtain ⟨same, _, next⟩ := stage_prefix prior.staged sent applied
    refine ⟨same.symm ▸ prior.saved, next, ?_, ?_⟩
    · rw [same]
      exact prior.ack

    -- A previous report would have closed this disk to new frames.
    intro report reportSent
    have closed := (prior.report report reportSent).1
    simp [Disk.stage, closed] at applied
  | flush _ prior => exact prior.flush
  | batch _ count prior =>
    -- A partial flush extends every earlier ACK. A disk that already
    -- reported its fence has no queued records left to publish.
    obtain ⟨drained, saved⟩ := flush_batch _ count
    refine ⟨?_, drained.symm ▸ prior.staged, ?_, ?_⟩
    · simp only [Disk.recover] at saved
      rw [saved]
      exact (List.take_prefix _ _).trans prior.staged
    · intro ack sent
      exact Nat.le_trans (prior.ack ack sent) (by simp [Disk.flushBatch])
    · intro report sent
      obtain ⟨closed, empty, same⟩ := prior.report report sent
      simp [Disk.flushBatch, closed, empty, same]
  | restart _ prior =>
    refine ⟨prior.saved, by simpa [Disk.recover, Disk.flush] using prior.saved, prior.ack, ?_⟩
    intro report reportSent
    exact ⟨(prior.report report reportSent).1, rfl, (prior.report report reportSent).2.2⟩
  | ack _ prior =>
    refine ⟨prior.saved, prior.staged, ?_, prior.report⟩
    intro ack ackSent
    rcases List.mem_cons.mp ackSent with rfl | older
    · exact Nat.le_refl _
    · exact prior.ack ack older
  | freeze _ applied prior =>
    unfold Disk.freeze at applied
    split at applied <;> simp at applied
    obtain ⟨rfl, rfl⟩ := applied

    have drained := prior.flush
    refine ⟨drained.saved, drained.staged, drained.ack, ?_⟩
    intro report reportSent
    refine ⟨rfl, rfl, ?_⟩
    rcases List.mem_cons.mp reportSent with rfl | older
    · rfl
    · exact (drained.report report older).2.2

/-- Every member of the active replica set still has the acknowledged
prefix after recovery. Later batches can only extend that prefix. -/
theorem Run.committed {writer : Writer segment Value} {sent : Nat → List Ack}
    (run : Run writer.issued disk (sent peer) reports) (valid : segment.valid) (member : peer ∈ segment.copies)
    (heard : Backed writer fun ack => ack ∈ sent ack.sender) :
    writer.issued.take writer.committed <+: disk.recover.saved := by
  -- The minimum includes this peer. Trace its count back to an ACK from
  -- this disk. A count of zero needs no witness on the network.
  have count := ((committed_iff (writerState := writer) valid _).mp (Nat.le_refl _)).2 peer member
  have safe := run.sound
  apply List.prefix_of_prefix_length_le (List.take_prefix _ _) safe.saved
  apply Nat.le_trans (List.length_take_le _ _)
  apply Nat.le_trans count
  rcases heard peer with zero | ack
  · simp [zero]
  · exact safe.ack _ ack

/-- The two sends may occur in either order, across any number of crashes. -/
theorem Run.fence (run : Run issued disk acks reports) {report : Report Value} (sent : report ∈ reports) :
    disk.fenced ∧ report.records <+: issued ∧ ∀ ack ∈ acks, ack.count ≤ report.records.length := by
  have safe := run.sound
  obtain ⟨closed, _, same⟩ := safe.report report sent
  rw [same]
  exact ⟨closed, safe.saved, safe.ack⟩

variable [DecidableEq Value] {data : List Value}

/-- The witness is an actual reply. Every other reply extends it. -/
theorem shortest (picked : choose segment reports = some data) :
    ∃ report ∈ reports, report.segment = segment ∧ report.sender ∈ segment.copies ∧ report.records = data ∧
      ∀ other ∈ reports, data <+: other.records := by
  unfold choose at picked
  split at picked <;> simp only [Option.map_eq_some_iff, reduceCtorEq] at picked
  rename_i valid
  obtain ⟨report, found, rfl⟩ := picked
  have sent := List.mem_of_find?_eq_some found
  have fits := List.find?_some found
  simp only [consistent, Bool.and_eq_true, List.all_eq_true, decide_eq_true_eq] at valid
  obtain ⟨⟨same, member⟩, _⟩ := valid.2 report sent
  exact ⟨report, sent, same, member, rfl, fun other member =>
    List.isPrefixOf_iff_prefix.mp (List.all_eq_true.mp fits other member)⟩

/-- Authenticate each message against the tape of the named disk. -/
theorem survives {writerState : Writer segment Value} {disks : ∀ peer, Disk segment peer Value}
    {replies : Nat → List Ack} {fences : Nat → List (Report Value)}
    (valid : segment.valid)
    (runs : ∀ peer ∈ segment.copies, Run writerState.issued (disks peer) (replies peer) (fences peer))
    (heard : Backed writerState fun ack => ack ∈ replies ack.sender)
    (sent : ∀ report ∈ reports, report ∈ fences report.sender) (picked : choose segment reports = some data) :
    writerState.issued.take writerState.committed <+: data := by
  obtain ⟨report, reportSent, _, member, rfl, _⟩ := shortest picked
  obtain ⟨_, common, all⟩ := (runs _ member).fence (sent report reportSent)
  have count := ((committed_iff (writerState := writerState) valid _).mp (Nat.le_refl _)).2 report.sender member

  apply List.prefix_of_prefix_length_le (List.take_prefix _ _) common
  apply Nat.le_trans (List.length_take_le _ _)
  apply Nat.le_trans count
  rcases heard report.sender with zero | ack
  · simp [zero]
  · exact all _ ack

end QuorumKit.SegmentedLog.History
