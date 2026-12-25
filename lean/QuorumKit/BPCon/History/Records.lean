import QuorumKit.BPCon.History.Reports

/-!
# Can the reader reopen an old vote as an empty slot?

A saved Steve. After a restart we get the very same bytes from A's
store. Show that any successful read returns Steve with A's original
promise and every approval. A store that returns an older image breaks
the premise. See Lamport, *Byzantizing Paxos by Refinement*, §5.
-/

namespace QuorumKit.BPCon.History

open Native

private theorem legal {i : Image} (valid : i.valid = true) :
    i.drawing.valid = true ∧ i.disk.floor < UInt64.size ∧ ∀ v ∈ i.entries, Answer.fits v := by
  simp only [Image.valid, Bool.and_eq_true, decide_eq_true_eq] at valid
  obtain ⟨⟨⟨⟨drawing, _, floor, _⟩, entries⟩, _⟩, _⟩ := valid
  exact ⟨drawing, floor, fun v member => (entries v member).1⟩

/-- A valid image fixes the drawing and the owner as well as the disk. -/
theorem sameImage {a b : Image} (left : a.valid = true) (right : b.valid = true)
    (same : a.bytes = b.bytes) : a = b := by
  obtain ⟨da, fa, ea⟩ := legal left
  obtain ⟨db, fb, eb⟩ := legal right
  have text := congrArg (fun data => data.data.toList) same
  simp only [Image.bytes, List.toList_toArray] at text
  obtain ⟨peer, rest⟩ := List.cons.inj text
  obtain ⟨_, body⟩ := List.cons.inj rest

  obtain ⟨drawing, _, round, fields⟩ := sameMessage da db body
  have floor := congrArg UInt64.toNat round
  change a.disk.floor % UInt64.size = b.disk.floor % UInt64.size at floor
  rw [Nat.mod_eq_of_lt fa, Nat.mod_eq_of_lt fb] at floor
  obtain ⟨flag, items⟩ := List.cons.inj fields
  obtain ⟨vote, approvals⟩ := sameColumns flag (sameEntries ea eb items)

  cases a with
  | mk _ _ x =>
    cases b with
    | mk _ _ y =>
      cases x
      cases y
      simp_all

variable {d : Drawing} {peer : UInt8} {data : ByteArray} {disk : Disk ByteArray}

/-- Every accepted parse accounts for the whole image. -/
theorem readImage (read : Image.read d peer data = some disk) :
    (Image.mk d peer disk).valid = true ∧ (Image.mk d peer disk).bytes = data := by
  simp [Image.read, guard, Option.bind_eq_some_iff] at read
  exact read.2.2

/-- Reopening the last complete image preserves all three parts of the
voter's disk. Rejection stops the voter. -/
theorem reopen {i : Image} (saved : i.valid = true) (read : Image.read d peer i.bytes = some disk) :
    i.drawing = d ∧ i.peer = peer ∧ i.disk = disk := by
  obtain ⟨valid, same⟩ := readImage read
  obtain rfl := sameImage saved valid same.symm
  exact ⟨rfl, rfl, rfl⟩

/-- The parser cannot change the voter byte on a signed page. The host
checks that byte under the corresponding key. -/
theorem readAnswer {row : Report ByteArray} (read : Answer.read d peer data = some row) :
    row.peer = peer.toNat ∧ (Answer.mk d row).check data = true := by
  simp [Answer.read, guard, Option.bind_eq_some_iff] at read
  obtain ⟨_, _, checked, rfl⟩ := read
  exact ⟨rfl, checked⟩

end QuorumKit.BPCon.History
