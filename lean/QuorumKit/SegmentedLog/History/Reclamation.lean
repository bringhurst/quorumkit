import QuorumKit.SegmentedLog.History.Append
import QuorumKit.SegmentedLog.History.Retention
import QuorumKit.SegmentedLog.Reclamation
import QuorumKit.Specification.Replicas

/-!
# What can a consumer still read after deletion?

Find each report on a disk that survives the unlink. For an expired
segment, recover the log start from the partition's durable commands.
In either case the producer can still recover the original position.
-/

namespace QuorumKit.SegmentedLog.Retention.Copies
open Batch (Record)

variable {segment : Segment} {s t : Copies segment} {r : Host.Replica} {target : Target}
  {file : File Record} {peer : Nat} {token : Pin}

/-- Both ends of the partition agree with the sealed file. The host
still checks the directory decision for an interior segment. -/
theorem repair_assignment (step : s.saved r token target = some t ∨ s.publish r target = some t) :
    r.phase = .idle ∧ available r.state.book.first segment ∧ available segment r.state.book.active ∧
    target.segment = segment ∧ target.revision = s.directory.revision := by
  have checked : s.current r target := by
    rcases step with saved | published
    · simp [Copies.saved, guard, Option.bind_eq_some_iff] at saved
      exact saved.1
    · simp [publish, guard, Option.bind_eq_some_iff] at published
      exact published.1
  simp only [current, installed, Bool.and_eq_true, beq_iff_eq] at checked
  obtain ⟨⟨⟨⟨idle, active⟩, first⟩, same⟩, revision⟩ := checked
  exact ⟨idle, first, active, same, revision⟩

theorem pin_assignment {purpose : Use} (step : s.pin r peer purpose = some (t, token)) :
    sameLog r.state.book.first segment ∧ available segment r.state.book.active := by
  simp [pin, guard, Option.bind_eq_some_iff] at step
  obtain ⟨installedHere, _, _, _, opened, _⟩ := step
  exact ⟨History.pin_assignment opened, (Bool.and_eq_true_iff.mp installedHere).2⟩

/-- A completed repair took its bytes from a pinned, verified source.
Only the later publication changes the number of available replicas. -/
theorem copied (step : s.saved r token target = some t) :
    t.directory = s.directory ∧ token.purpose = .repair ∧
    (∃ source, s.inspect token.copy = some source ∧ token ∈ source.pins ∧
      s.directory.fetch source.image = some s.directory.records) ∧
    ∃ spare, t.files target.copy = some spare ∧ spare.image.saved = s.directory.records := by
  simp [saved, guard, Option.bind_eq_some_iff] at step
  obtain ⟨_, _, source, found, ⟨purpose, held⟩, bytes, read, rfl⟩ := step

  -- The source can have an extra tail. Only the sealed prefix reaches
  -- the spare. Use its exact contents as the witness for the new file.
  have exactBytes := (History.fetched read).2
  subst bytes
  refine ⟨rfl, purpose, ⟨source, found, held, read⟩, ?_⟩
  simp [put]

/-- The ID in a collected report comes from the file in that slot. -/
private theorem inspected (found : s.inspect peer = some file) : file.image.copy = peer := by
  simp [inspect, guard, Option.bind_eq_some_iff] at found
  obtain ⟨_, _, ⟨id, _⟩, rfl⟩ := found
  exact id

private theorem backing (report : Inventory.mk segment s.directory.revision peer s.directory.records ∈ s.reports) :
    ∃ file, s.inspect peer = some file ∧ file.image.saved = s.directory.records := by
  obtain ⟨id, _, result⟩ := List.mem_filterMap.mp report
  obtain ⟨found, hit, same⟩ := Option.map_eq_some_iff.mp result
  have key : id = peer := (inspected hit).symm.trans (congrArg Inventory.copy same)
  exact ⟨found, key ▸ hit, congrArg Inventory.saved same⟩

/-- Count actual files in the resulting store. A directory entry on
its own would also count a failed disk or an unfinished repair. -/
def Enough (s : Copies segment) : Prop :=
  segment.copies.length ≤ s.directory.copies.length ∧ s.directory.copies.Nodup ∧
    ∀ id ∈ s.directory.copies, ∃ file,
      s.inspect id = some file ∧ file.image.saved = s.directory.records

/-- A spare enters the directory only after its own disk passes the
seal check. The repair worker's earlier observation cannot replace it. -/
theorem published {first : Archive segment Record} (changes : History.Changes first s.directory)
    (step : s.publish r target = some t) :
    History.Changes first t.directory ∧ ∃ file, s.inspect target.copy = some file ∧
      file.image.saved = first.records := by
  simp [publish, guard, Option.bind_eq_some_iff] at step
  obtain ⟨_, file, found, _, added, rfl⟩ := step
  have bytes := congrArg Inventory.saved (History.expanded added).1
  exact ⟨.add changes added, file, found, bytes.trans changes.same⟩

/-- Carry the original seal through removal too. The remaining disks
must still answer at the new revision. -/
theorem retired {first : Archive segment Record} (changes : History.Changes first s.directory)
    (step : s.retire target = some t) :
    History.Changes first t.directory ∧ target.copy ∉ t.directory.copies ∧ t.Enough := by
  simp [retire, guard, Option.bind_eq_some_iff] at step
  obtain ⟨_, directory, change, rfl⟩ := step
  obtain ⟨_, gone, _, checked, same⟩ := History.removed change
  obtain ⟨_, count, distinct, covered⟩ := of_decide_eq_true checked
  refine ⟨.drop changes change, gone, count, distinct, fun id member => ?_⟩
  obtain ⟨_, hit, data⟩ := backing (covered id member)

  -- Retirement advances the revision. The same file answers the next
  -- inspection with a new stamp and the same bytes.
  simp [inspect, guard, Option.bind_eq_some_iff] at hit
  obtain ⟨old, present, identity, rfl⟩ := hit
  exact ⟨{ old with image.revision := directory.revision },
    by simp [inspect, present, identity, guard], data.trans same.symm⟩

/-- Neither a valid retirement nor an expiration can authorize deletion
under a log start from a different generation. -/
theorem erase_assignment (step : s.erase r target = some t) :
    sameLog r.state.book.first segment ∧ available segment r.state.book.active := by
  simp [erase, guard, Option.bind_eq_some_iff] at step
  obtain ⟨installedHere, _, _, allowed, _⟩ := step
  exact ⟨History.delete_assignment allowed, (Bool.and_eq_true_iff.mp installedHere).2⟩

/-- A live copy needs the original replication factor on other disks.
An expired one needs the whole seal below the durable log start. -/
theorem erased (step : s.erase r target = some t) :
    r.phase = .idle ∧ target.segment = segment ∧ target.revision = s.directory.revision ∧
    (∃ file, s.inspect target.copy = some file ∧ file.pins = []) ∧
    t.files target.copy = none ∧ t.directory = s.directory ∧
    ((segment.number < r.state.book.first.number ∧
      segment.start + s.directory.records.length ≤ r.state.book.first.start) ∨ t.Enough) := by
  simp [erase, guard, Option.bind_eq_some_iff] at step
  obtain ⟨installedHere, file, found, allowed, rfl⟩ := step
  have idle := eq_of_beq (Bool.and_eq_true_iff.mp installedHere).1
  obtain ⟨identity, _, revision, _, _, empty, _, gone | live⟩ := History.delete_safe allowed
  · exact ⟨idle, identity, revision, ⟨file, found, empty⟩, by simp [put], rfl, .inl gone⟩
  · obtain ⟨outside, count, distinct, covered⟩ := live
    refine ⟨idle, identity, revision, ⟨file, found, empty⟩, by simp [put], rfl,
      .inr ⟨count, distinct, fun id member => ?_⟩⟩
    have other : id ≠ target.copy := fun same => outside (same ▸ member)
    obtain ⟨survivor, hit, data⟩ := backing (covered id member)
    exact ⟨survivor, by simpa [inspect, put, other] using hit, data⟩

/-- For a live segment, count readable copies *after* the unlink. The
host checks the placement of the surviving directory before it erases
the retired file. Two disk IDs can name disks on one machine. -/
theorem erased_live (step : s.erase r target = some t) (live : r.state.book.first.number ≤ segment.number)
    {host : Nat → Nat} (spread : (s.directory.copies.map host).Nodup) :
    Specification.Replicas segment.copies.length s.directory.copies id host
      (fun disk records => ∃ file, t.inspect disk = some file ∧ file.image.saved = records)
      s.directory.records := by
  obtain ⟨_, _, _, _, _, same, permission⟩ := erased step
  have enough := permission.resolve_left (fun expired => Nat.not_lt_of_ge live expired.1)

  -- The unlink only removes the retired file. The directory still
  -- identifies the same seal and the same disks that must answer.
  unfold Enough at enough
  rw [same] at enough
  obtain ⟨count, distinct, saved⟩ := enough
  exact ⟨count, by simpa using distinct, spread, saved⟩

end QuorumKit.SegmentedLog.Retention.Copies

namespace QuorumKit.SegmentedLog.History
open Batch (Bytes Record)

/-- Link the seal to the frame the producer committed. Each disk's
fence covers all its ACKs. Directory changes preserve the chosen bytes. -/
theorem Committed.archived {segment : Segment} {writer : Writer segment Record} {index : Nat}
    {item : Record} {before after : Journal Bytes} {first last : Archive segment Record}
    {disks : ∀ peer, Disk segment peer Record} {acks : Nat → List Ack}
    {fences : Nat → List (Report Record)} {batch : List (Report Record)}
    (fact : Committed before after writer index item)
    (runs : ∀ peer ∈ segment.copies, Run writer.issued (disks peer) (acks peer) (fences peer))
    (heard : Backed writer fun ack => ack ∈ acks ack.sender)
    (sent : ∀ report ∈ batch, report ∈ fences report.sender)
    (picked : choose segment batch = some first.records) (changes : Changes first last) :
    last.records[index]? = some item := by
  have kept := survives fact.valid runs heard sent picked
  have frame : (writer.issued.take writer.committed)[index]? = some item := by
    rw [List.getElem?_take_of_lt fact.covered, fact.frame]

  -- The seal can extend past the last acknowledged record. Its earlier
  -- offsets still name the corresponding frames of the committed prefix.
  rw [changes.same]
  obtain ⟨within, value⟩ := List.getElem?_eq_some_iff.mp frame
  exact (List.prefix_iff_getElem?.mp kept index within).trans (congrArg some value)

end QuorumKit.SegmentedLog.History

namespace QuorumKit.SegmentedLog.Host
open Batch (Bytes Record)
open Retention (Copies Target)

/-- At unlink the partition has no outstanding callback. Its committed
log must reconstruct the same start, retry table and active writer.
Use `Committed.archived` to identify the record under this seal. -/
theorem Execution.reclaimed {origin : Nat} {r t : Replica} {events : List Event}
    {before : Journal Bytes} {segment : Segment} {writer : Writer segment Record}
    {index : Nat} {item : Record} {s next : Copies segment} {target : Target}
    (execution : Execution origin r events t) (aligned : Aligned origin r)
    (save : before.commit writer index = some (r.state.book, item))
    (archived : s.directory.records[index]? = some item) (unlink : s.erase t target = some next) :
    boot origin t.disk = some t ∧
    retry t.state.book.results (some item.request) item.value = .committed item.position ∧
    ((History.view t.state.book).expired item.position.offset t.state.book.first.start ∨
      (next.Enough ∧ ∀ id ∈ next.directory.copies, ∃ file,
        next.inspect id = some file ∧ file.image.saved[index]? = some item)) := by
  obtain ⟨idle, _, _, _, _, same, safe⟩ := Copies.erased unlink
  obtain ⟨stored, _, run⟩ := execution.project aligned
  have fact := History.committed_frame save
  have answer := ((run.continues .now).preserves fact).2.2.2 item.value
  refine ⟨?_, by simpa using answer, ?_⟩
  · -- The idle phase rules out the one-slot gap between sync and apply.
    simp only [Aligned, idle] at stored
    rw [stored.booted, ← idle]
  · rcases safe with ⟨_, trimmed⟩ | enough
    · -- Translate the segment-local index to the caller's absolute offset.
      have within := (List.getElem?_eq_some_iff.mp archived).choose
      have past : item.position.offset < t.state.book.first.start := by
        rw [fact.address, Segment.address]
        exact Nat.lt_of_lt_of_le (Nat.add_lt_add_left within _) trimmed
      exact .inl (by simp [History.view, read, past])
    · refine .inr ⟨enough, fun id member => ?_⟩
      obtain ⟨file, found, bytes⟩ := enough.2.2 id member
      exact ⟨file, found, by rw [bytes, same, archived]⟩

end QuorumKit.SegmentedLog.Host
