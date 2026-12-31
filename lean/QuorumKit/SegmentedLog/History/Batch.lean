import QuorumKit.SegmentedLog.Batch
import QuorumKit.SegmentedLog.Seal

/-!
# Can a torn write change an acknowledged record?

Decode one field with an arbitrary suffix, then one frame, then the whole
batch. Use the byte boundary in the synced marker to discard everything
that a later write might have left behind. The index carries no authority.
-/

namespace QuorumKit.SegmentedLog.Batch
open Foundation.BigEndian (bytes bytes_length roundTrip)

private theorem slice (raw rest : Bytes) : field (raw ++ rest) raw.length = some (raw, rest) := by
  simp [field]

private theorem read_word {n : Nat} (small : n < 256 ^ 8) (rest : Bytes) :
    word (bytes 8 n ++ rest) = some (n, rest) := by
  have split := slice (bytes 8 n) rest
  rw [bytes_length] at split
  simp [word, split, roundTrip small]

/-- Payload bytes can look like a header. Only the length of this frame
chooses where to start reading the next idempotency key. -/
theorem read_frame {item : Record} (valid : fits item) (rest : Bytes) :
    unpack (frame item ++ rest) = some (item, rest) := by
  obtain ⟨key, origin, offset, size⟩ := of_decide_eq_true valid
  simp [unpack, frame, List.append_assoc, read_word key, read_word origin, read_word offset,
    read_word size, slice]

theorem read_batch {items : List Record} {data : Bytes} (written : pack items = some data) :
    scan items.length data = some items := by
  simp [pack] at written
  obtain ⟨valid, rfl⟩ := written
  induction items with
  | nil => rfl
  | cons item rest ih =>
    -- Discharge the fit checks separately. No field was truncated when
    -- the writer converted its natural numbers into machine words.
    have first := valid item List.mem_cons_self
    have others := ih (fun x h => valid x (List.mem_cons_of_mem item h))
    simp [scan, read_frame first, others]

variable {segment : Segment} {peer : Nat} {disk : Disk segment peer Record} {files : Files}

/-- Keep any bytes written after the sync, including a whole extra frame.
The old marker cuts them all off. A stale index is harmless on reopen. -/
theorem reopened (written : prepare disk = some files) (tail : Bytes) (stale : List Nat) :
    recover segment peer { files with data := files.data ++ tail, index := stale } =
      some (disk.recover, starts 0 disk.saved) := by
  simp [prepare, Option.bind_eq_some_iff] at written
  obtain ⟨data, packed, rfl⟩ := written
  simp [recover, guard, read_batch packed, Disk.recover]

/-- Every ACK issued after this flush names the same prefix the new
process opens. The unflushed part of the queue can disappear. -/
theorem flushed {count : Nat} (written : prepare (disk.flushBatch count) = some files)
    (tail : Bytes) (stale : List Nat) :
    ∃ recovered index, recover segment peer { files with data := files.data ++ tail, index := stale } =
      some (recovered, index) ∧ recovered.ack = (disk.flushBatch count).ack ∧
      recovered.saved = disk.saved ++ disk.pending.take count ∧ recovered.pending = [] := by
  exact ⟨_, _, reopened written tail stale, rfl, rfl, rfl⟩

/-- The report and the image come from the same freeze. After a crash
that disk still has every reported byte and refuses every new frame. -/
theorem fenced {stopped : Disk segment peer Record} {report : Report Record}
    (freeze : disk.freeze segment = some (stopped, report)) (written : prepare stopped = some files)
    (tail : Bytes) (stale : List Nat) :
    ∃ recovered index, recover segment peer { files with data := files.data ++ tail, index := stale } =
      some (recovered, index) ∧ recovered.saved = report.records ∧
      ∀ sender request, recovered.stage sender request = none := by
  refine ⟨_, _, reopened written tail stale, ?_⟩
  simp [Disk.freeze] at freeze
  obtain ⟨_, rfl, rfl⟩ := freeze
  simp [Disk.recover, Disk.stage]

/-- An incomplete published file is a storage fault. Never fall back to
a shorter log, which could undo an acknowledgment or a saved fence. -/
theorem short (missing : files.data.length < files.marker.size) : recover segment peer files = none := by
  simp [recover, guard, Nat.not_le_of_lt missing]

end QuorumKit.SegmentedLog.Batch
