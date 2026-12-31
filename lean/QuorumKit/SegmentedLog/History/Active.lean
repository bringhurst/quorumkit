import QuorumKit.SegmentedLog.Active
import QuorumKit.Specification.ReplicatedLog

/-!
# Can another ACK from A speak for C?

With counts 7, 7 and 6, look up the entry at index 6. A delayed ACK
from A leaves the count at C alone. The minimum still stops at six.
The argument works for any fixed list of copies.
-/

namespace QuorumKit.SegmentedLog.History

variable {Value : Type} {segment : Segment} {peer : Nat}
  {writerState : Writer segment Value} {disk : Disk segment peer Value} {ack : Ack}

/-- Each append fixes the next index. Later frames leave earlier entries alone. -/
theorem issued {writer : Nat} {record : Value} {next : Writer segment Value} {frame : Frame Value}
    (step : writerState.append writer record = some (next, frame)) :
    writer = segment.writer ∧ writerState.issued <+: next.issued ∧ next.issued[frame.index]? = some frame.record := by
  unfold Writer.append at step
  split at step <;> simp at step
  rename_i valid
  obtain ⟨rfl, rfl⟩ := step
  exact ⟨valid.2, ⟨[record], rfl⟩, by simp⟩

theorem ignored (checked : ack.segment ≠ segment ∨ ack.sender ∉ segment.copies ∨
    writerState.issued.length < ack.count ∨ ack.count ≤ writerState.counts ack.sender) :
    writerState.hear ack = writerState := by
  unfold Writer.hear
  split
  · rename_i valid
    obtain ⟨same, member, fits, later⟩ := valid
    rcases checked with old | unknown | large | earlier
    · contradiction
    · contradiction
    · omega
    · omega
  · rfl

/-- The tape contains every ACK the host could deliver. It can omit
any disk that never replied. A zero count needs no message. -/
def Backed (writerState : Writer segment Value) (tape : Ack → Prop) : Prop :=
  ∀ peer, writerState.counts peer = 0 ∨ tape ⟨segment, peer, writerState.counts peer⟩

variable {tape : Ack → Prop}

theorem empty (segment : Segment) (Value : Type) (tape : Ack → Prop) :
    Backed ({} : Writer segment Value) tape := fun _ => .inl rfl

theorem Backed.append {writer : Nat} {record : Value} {next : Writer segment Value} {frame : Frame Value}
    (before : Backed writerState tape) (step : writerState.append writer record = some (next, frame)) :
    Backed next tape := by
  unfold Writer.append at step
  split at step <;> simp at step
  obtain ⟨rfl, _⟩ := step
  exact before

theorem Backed.hear (before : Backed writerState tape) (sent : tape ack) : Backed (writerState.hear ack) tape := by
  intro peer
  unfold Writer.hear
  split
  · rename_i checked
    dsimp only
    split
    · subst peer
      exact .inr (by rw [← checked.1] <;> exact sent)
    · exact before peer
  · exact before peer

private theorem minimum (counts : List Nat) (last count : Nat) :
    count ≤ counts.foldr min last ↔ count ≤ last ∧ ∀ reported ∈ counts, count ≤ reported := by
  induction counts with
  | nil => simp
  | cons reported remaining rest => simp [Nat.le_min, rest, and_left_comm]

/-- Every disk, including the writer's, must cover the advertised count. -/
theorem committed_iff (valid : segment.valid) (count : Nat) :
    count ≤ writerState.committed ↔ count ≤ writerState.issued.length ∧
      ∀ peer ∈ segment.copies, count ≤ writerState.counts peer := by
  simp [Writer.committed, valid, minimum]

theorem advances (writerState : Writer segment Value) (ack : Ack) :
    writerState.committed ≤ (writerState.hear ack).committed := by
  by_cases valid : segment.valid
  · obtain ⟨fits, all⟩ := (committed_iff (writerState := writerState) valid _).mp (Nat.le_refl _)
    rw [committed_iff valid]
    unfold Writer.hear
    split
    · rename_i checked
      refine ⟨fits, fun peer member => ?_⟩
      dsimp only
      split
      · subst peer
        exact Nat.le_trans (all _ member) (Nat.le_of_lt checked.2.2.2)
      · exact all peer member
    · exact ⟨fits, all⟩
  · simp [Writer.committed, valid]

/-- The writer's sequence fixes what each authenticated frame can carry.
Staging exactly the next index extends the prefix by that entry. -/
theorem stage_prefix {issued : List Value} {next : Disk segment peer Value} {frame : Frame Value} {sender : Nat}
    (before : disk.flush.saved <+: issued) (sent : issued[frame.index]? = some frame.record)
    (step : disk.stage sender frame = some next) :
    next.saved = disk.saved ∧ next.fenced = false ∧ next.flush.saved <+: issued := by
  unfold Disk.stage at step
  split at step <;> simp only [Option.some.injEq, reduceCtorEq] at step
  · rename_i checked
    obtain ⟨_, _, _, _, openDisk, index⟩ := checked
    subst next
    refine ⟨rfl, openDisk, ?_⟩

    -- Include queued frames in the prefix. The next one on the wire
    -- must follow the entire queue, even after a partial flush.
    have endIndex : frame.index = disk.flush.saved.length := by simpa [Disk.flush] using index
    obtain ⟨tail, rfl⟩ := before
    rw [endIndex, List.getElem?_append_right (Nat.le_refl _), Nat.sub_self] at sent
    cases tail with
    | nil => contradiction
    | cons first rest =>
      have same : first = frame.record := Option.some.inj sent
      exact ⟨rest, by simp [Disk.flush, same]⟩

/-- A batch moves the boundary between saved and queued records. A crash
immediately after the batch loses just the remaining suffix. -/
theorem flush_batch (disk : Disk segment peer Value) (count : Nat) :
    (disk.flushBatch count).flush = disk.flush ∧
    (disk.flushBatch count).recover.saved = disk.flush.saved.take (disk.saved.length + count) := by
  -- Taking the first `count` and dropping the same number reconstructs
  -- the queue. The old saved length accounts for the rest of the prefix.
  simp [Disk.flushBatch, Disk.flush, Disk.recover, List.take_append]
  exact (List.take_of_length_le (Nat.le_add_right _ _)).symm

/-- Compare all published lengths against the one writer's sequence. -/
theorem agreement (issued : List Value) (counts : List Nat) :
    Specification.PrefixAgreement (counts.map fun count => issued.take count) := by
  intro left observedLeft right observedRight
  obtain ⟨firstCount, _, rfl⟩ := List.mem_map.mp observedLeft
  obtain ⟨secondCount, _, rfl⟩ := List.mem_map.mp observedRight

  rcases Nat.le_total (issued.take firstCount).length (issued.take secondCount).length with checked | checked
  · exact .inl (List.prefix_of_prefix_length_le (List.take_prefix _ _) (List.take_prefix _ _) checked)
  · exact .inr (List.prefix_of_prefix_length_le (List.take_prefix _ _) (List.take_prefix _ _) checked)

end QuorumKit.SegmentedLog.History
