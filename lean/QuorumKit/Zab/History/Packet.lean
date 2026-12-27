import QuorumKit.Zab.Packet

/-!
# Did the reply name the same edit?

Try swapping the halves of a zxid or adding a byte after the packet.
Check the entire record in both directions. The proposal proof keeps
the transaction bytes, including the copy of the zxid in TxnHeader.
-/

namespace QuorumKit.Zab.History
open Packet
open Foundation.BigEndian (bytes_length read_field read)

private theorem width (x : Nat) : (word x).size = 4 := by
  simp [word, bytes_length]

private theorem field (before after : ByteArray) {x : Nat} (fits : x < 2^32) :
    read (before ++ word x ++ after) before.size 4 = some x :=
  read_field before after (n := 4) fits

private theorem payload (before value : ByteArray) (size : before.size = 16) :
    (before ++ value ++ word 0xffffffff).extract 16
      ((before ++ value ++ word 0xffffffff).size - 4) = value := by
  have bytes : (before ++ (value ++ word 0xffffffff)).extract before.size
      (before.size + value.size) = value :=
    (ByteArray.extract_append_size_add (i := 0) (j := value.size)).trans
      (ByteArray.extract_append_eq_left rfl)
  simpa [ByteArray.append_assoc, width, size, ← Nat.add_assoc] using bytes

/-- Each valid packet survives the trip through Jute's binary format. -/
theorem round_trip (p : Packet) (valid : p.valid) : p.encode.bind decode = some p := by
  have id := (Bool.and_eq_true_iff.mp valid).1
  simp only [Zxid.valid, decide_eq_true_eq] at id
  have tag : p.kind < 2^32 := by cases p <;> simp [kind]

  let rest := p.body ++ word 0xffffffff
  let start := word p.kind ++ word p.id.epoch
  have first := field ByteArray.empty (word p.id.epoch ++ word p.id.counter ++ rest) tag
  have high := field (word p.kind) (word p.id.counter ++ rest) (x := p.id.epoch) (by omega)
  have low := field start rest (x := p.id.counter) (by omega)
  simp only [rest, start, ByteArray.empty_append, ByteArray.append_assoc,
    ByteArray.size_empty, ByteArray.size_append, width, Nat.reduceAdd] at first high low

  let data := start ++ word p.id.counter ++ rest
  have fits : 20 ≤ data.size ∧ data.size ≤ 20 + 0xfffff := by
    cases p <;> simp [data, start, rest, body, width, Packet.valid] at valid ⊢ <;> omega

  have readTag : read data 0 4 = some p.kind := by
    simpa only [data, start, rest, ByteArray.append_assoc] using first
  have readZxid : readId data 4 = some p.id := by
    simp [readId, data, start, rest, ByteArray.append_assoc, high, low]
  have encoded : p.encode = some data := by
    simp [encode, valid, data, start, rest, ByteArray.append_assoc]

  rw [encoded, Option.bind_some, decode]
  simp only [guard, fits, pure, bind, Option.bind, readTag, readZxid]
  cases p with
  | proposal tx =>
    have value : data.extract 16 (data.size - 4) = tx.value := by
      have same := payload (start ++ word tx.id.counter ++ word tx.value.size) tx.value
        (by simp [start, width])
      simpa only [data, rest, Packet.id, body, ByteArray.append_assoc] using same
    simp [kind, Packet.id, value, encoded]
  | ack z => simp [kind, Packet.id, encoded]
  | commit z => simp [kind, Packet.id, encoded]

/-- Successful decoding leaves no unaccounted bytes. -/
theorem complete_packet {data : ByteArray} {p : Packet} (accepted : decode data = some p) :
    p.encode = some data := by
  simp [decode, guard, Option.bind_eq_some_iff] at accepted
  obtain ⟨_, _, _, _, _, result⟩ := accepted
  split at result <;> simp [Option.bind_eq_some_iff] at result <;> grind

/-- ZooKeeper reads the ID in TxnHeader. Our follower uses the one on the packet. -/
theorem proposal_id {data : ByteArray} {tx : Transaction ByteArray}
    (accepted : decode data = some (.proposal tx)) :
    readId tx.value 12 = some tx.id := by
  have encoded := complete_packet accepted
  unfold encode at encoded
  split at encoded
  · rename_i checked
    simp [valid] at checked
    exact checked.2.2.2
  · contradiction

end QuorumKit.Zab.History
