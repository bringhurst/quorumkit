import QuorumKit.ABD.Records

/-!
# Will B reuse a request after a restart?

B saved request 258 and the name Steve followed by a zero. Read the
whole image back, including the request, the writer's reservation and
that last byte. The store has to return the most recent complete save.
-/

namespace QuorumKit.ABD.History

open Record Foundation.BigEndian

private def addByte (byte : UInt8) (sums : UInt32 × UInt32) : Id (ForInStep (UInt32 × UInt32)) :=
  let a := (sums.1 + byte.toUInt32) % 65521
  .yield (a, (sums.2 + a) % 65521)

private def pack (sums : UInt32 × UInt32) := (sums.2 <<< 16) ||| sums.1

/-- The scan counts up from zero. Lean's byte iterator counts the
remaining bytes down to zero. At each cut both see the same byte and
pass the same two sums to the next iteration. -/
private theorem sameSums (data : ByteArray) (n : Nat) (h : n ≤ data.size) (a b : UInt32) :
    checksum.loop data (data.size - n) a b = pack (ByteArray.forIn.loop (m := Id) data addByte n h (a, b)) := by
  induction n generalizing a b with
  | zero =>
    simp [checksum.loop, ByteArray.forIn.loop, pack]
    rfl
  | succ n ih =>
    -- There are n + 1 bytes left. Read this one and advance the index
    -- to the start of the suffix of length n.
    have more : data.size - (n + 1) < data.size := by omega
    rw [checksum.loop, dite_eq_left more, ByteArray.forIn.loop]
    rw [show data.size - (n + 1) + 1 = data.size - n by omega, ih (by omega)]
    simp only [addByte, bind, show data.size - 1 - n = data.size - (n + 1) by omega]

/-- The disk field still contains the two sums from RFC 1950, §2.2.
This includes the initial pair for an empty input. -/
theorem checksum_eq (data : ByteArray) : checksum data = (Id.run do
    let mut a : UInt32 := 1
    let mut b : UInt32 := 0
    for byte in data do
      a := (a + byte.toUInt32) % 65521
      b := (b + a) % 65521
    return word ((b <<< 16) ||| a).toNat) := by
  have same := sameSums data data.size (Nat.le_refl _) 1 0
  rw [Nat.sub_self] at same
  unfold checksum
  rw [same]
  rfl

private theorem width (x : Nat) : (word x).size = 8 := by
  simp [word, bytes_length]

private theorem number (before after : ByteArray) {x : Nat} (fits : x < 2^64) :
    read (before ++ word x ++ after) before.size 8 = some x :=
  read_field before after (n := 8) fits

private def cell (c : Cell ByteArray) : ByteArray := tag c.tag ++ field c.value

/-- Appending the payload directly preserves the tag and the four-byte
length at any position in a packet or disk image. -/
theorem appended_cell (out : ByteArray) (c : Cell ByteArray) :
    appendCell out c = out ++ (tag c.tag ++ field c.value) := by
  simp [appendCell, field, ByteArray.append_assoc]

private theorem contents (before after : ByteArray) (c : Cell ByteArray) :
    (before ++ cell c ++ after).extract (before.size + 20) (before.size + 20 + c.value.size) = c.value := by
  let start := before ++ tag c.tag ++ (bytes 4 c.value.size).toByteArray
  have size : start.size = before.size + 20 := by
    simp [start, tag, width, bytes_length, Nat.add_assoc]
  have get : (start ++ (c.value ++ after)).extract start.size (start.size + c.value.size) = c.value :=
    (ByteArray.extract_append_size_add (i := 0) (j := c.value.size)).trans
      (ByteArray.extract_append_eq_left rfl)
  rw [size] at get
  simpa only [start, cell, field, ByteArray.append_assoc] using get

private theorem saved_cell (config : Register) (before after : ByteArray) (c : Cell ByteArray)
    (counter : c.tag.counter < 2^64) (writer : c.tag.writer < 2^64)
    (size : c.value.size ≤ 65536) (initial : c.tag.counter ≠ 0 ∨ c.value = config.initial) :
    readCell config (before ++ cell c ++ after) before.size (before.size + 20 + c.value.size) = some c := by
  have high := number before (word c.tag.writer ++ field c.value ++ after) counter
  have low := number (before ++ word c.tag.counter) (field c.value ++ after) writer
  have value := contents before after c
  simp only [cell, tag, ByteArray.append_assoc, ByteArray.size_append, width] at high low value ⊢
  have endPos : before.size + 20 + c.value.size ≤ before.size + 20 + 65536 := by omega
  simp [readCell, readTag, high, low, value, endPos, initial, guard]

private theorem fields_fit {config : Register} {peer : Nat} {disk : Disk ByteArray}
    (group : config.valid peer) (valid : disk.valid (config.site peer)) :
    disk.sequence < 2^64 ∧ disk.reserved < 2^64 ∧
      disk.cell.tag.counter < 2^64 ∧ disk.cell.tag.writer < 2^64 := by
  simp only [Disk.valid, Bool.and_eq_true_iff, decide_eq_true_eq] at valid
  obtain ⟨⟨⟨tag, _⟩, seq, gen, _, floor⟩, _⟩ := valid
  have small := (of_decide_eq_true (Bool.and_eq_true_iff.mp group).1).2.1
  have reservation : disk.reserved ≤ disk.cell.tag.counter := by
    by_cases empty : disk.reserved = 0
    · omega
    simp only [Disk.floor, empty, ite_false, Tag.le_iff] at floor
    omega

  unfold Site.allows at tag
  split at tag
  · have zero := of_decide_eq_true tag
    rw [zero] at reservation ⊢
    simp only [Tag.initial] at reservation ⊢
    omega
  · simp only [Bool.and_eq_true_iff] at tag
    obtain ⟨⟨bound, member⟩, _⟩ := tag
    have counter := of_decide_eq_true bound
    have writer : disk.cell.tag.writer < config.size := List.mem_range.mp (List.contains_iff_mem.mp member)
    omega

/-- A saved image reopens with exactly the original cell and both
counters. The caller starts idle, including after a lost write reply. -/
theorem recover_image {config : Register} {peer : Nat} {disk : Disk ByteArray}
    (group : config.valid peer) (valid : disk.valid (config.site peer))
    (size : disk.cell.value.size ≤ 65536)
    (initial : disk.cell.tag.counter ≠ 0 ∨ disk.cell.value = config.initial) :
    recover config peer disk.generation (image config peer disk) =
      some { site := config.site peer, disk } := by
  obtain ⟨sequence, reserved, counter, writer⟩ := fields_fit group valid
  let start := header config peer "AbdDisk1" ++ word disk.generation
  let pos := start ++ word disk.sequence ++ word disk.reserved
  let check := checksum (pos ++ cell disk.cell)
  have checkSize : check.size = 8 := width _
  have cellSize : (cell disk.cell).size = 20 + disk.cell.value.size := by
    simp [cell, tag, field, width, bytes_length, ← Nat.add_assoc]

  have seq := number start (word disk.reserved ++ cell disk.cell ++ check) sequence
  have reserve := number (start ++ word disk.sequence) (cell disk.cell ++ check) reserved
  have saved := saved_cell config pos check disk.cell counter writer size initial
  have stop : (pos ++ cell disk.cell ++ check).size - 8 = pos.size + 20 + disk.cell.value.size := by
    rw [ByteArray.size_append, ByteArray.size_append, checkSize, cellSize]
    omega

  -- Regroup the bytes into the fields used by the decoder lemmas above.
  simp only [image, appended_cell]
  change recover config peer disk.generation (pos ++ cell disk.cell ++ check) = _
  unfold recover
  rw [stop]
  simp only [pos, start, ByteArray.size_append, width, ByteArray.append_assoc, Nat.reduceAdd] at seq reserve saved ⊢
  rw [seq, reserve, saved]
  simp [Replica.reopen, valid, image, appended_cell, cell, check, pos, start, ByteArray.append_assoc, guard]

/-- Reject trailing bytes, a foreign owner or any other mismatch with
the complete record for this peer. -/
theorem recovered_image {config : Register} {peer generation : Nat} {data : ByteArray}
    {boot : Replica ByteArray} (opened : recover config peer generation data = some boot) :
    boot.site = config.site peer ∧ boot.pending = .idle ∧ boot.disk.generation = generation ∧
    image config peer boot.disk = data := by
  simp [recover, Replica.reopen, guard, Option.bind_eq_some_iff] at opened
  obtain ⟨_, _, _, _, _, _, ⟨_, rfl⟩, same⟩ := opened
  exact ⟨rfl, rfl, rfl, same⟩

theorem decoded_packet {config : Register} {sender : Nat} {data : ByteArray} {message : Message ByteArray}
    (accepted : Record.decode config sender data = some message) : packet config sender message = data := by
  simp [Record.decode, guard, Option.bind_eq_some_iff] at accepted
  exact accepted.2

end QuorumKit.ABD.History
