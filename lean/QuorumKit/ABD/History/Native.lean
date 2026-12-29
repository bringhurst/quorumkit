import QuorumKit.ABD.Native
import QuorumKit.ABD.History.Replica

/-!
# Does selecting a peer select the right bytes?

Bob sees two replies with the same tag. Look up the name in the row the
binding chose. Would we get the same answer if we sent both names to Lean?
The comparison never inspects a value, even on a tie.
-/

namespace QuorumKit.ABD.History

variable {α : Type} (bytes : UInt64 → α)

def lookup (answer : Report UInt64) : Report α :=
  ⟨answer.request, answer.peer, answer.cell.tag, bytes answer.cell.value⟩

private theorem highest_lookup (answers : List (Report UInt64)) :
    highest (answers.map (lookup bytes)) = (highest answers).map (lookup bytes) := by
  induction answers with
  | nil => rfl
  | cons head tail ih =>
    simp only [List.map_cons, highest, ih]
    cases highest tail with
    | none => rfl
    | some best =>
      by_cases newer : head.cell.tag < best.cell.tag <;> simp [newer, lookup]

/-- The host stores one value per peer. `Native.report` uses that peer
number as the index. A result below `size` selects the entire pair. -/
theorem select_bytes (size queries copies owner sequence : UInt64) (reports : Array (Report UInt64))
    (success : Native.select size queries copies owner sequence reports < size) :
    ∃ best, select (Native.group size queries copies) (Native.request owner sequence)
        reports.toList = some best ∧
      select (Native.group size queries copies) (Native.request owner sequence)
        (reports.toList.map (lookup bytes)) = some (lookup bytes best) ∧
      (lookup bytes best).cell.value = bytes (Native.select size queries copies owner sequence reports) := by
  simp only [Native.select] at success ⊢
  cases chosen : select (Native.group size queries copies) (Native.request owner sequence) reports.toList with
  | none =>
    simp only [chosen] at success
    have bound := UInt64.toNat_lt size
    have below := UInt64.lt_iff_toNat_lt.mp success
    split at below
    · exact False.elim (Nat.lt_irrefl _ below)
    · change 2^64 - 1 < size.toNat at below
      omega
  | some best =>
    refine ⟨best, rfl, ?_, rfl⟩
    simp only [select, List.all_map, List.map_map, Function.comp_def, highest_lookup, lookup]
    unfold select at chosen
    split at chosen
    · rename_i enough
      rw [ite_eq_left enough, chosen]
      rfl
    · contradiction

/-- A caller waiting for more reports already has distinct voters,
all answering the same query. It cannot copy a name yet. -/
theorem waiting_for_reports (size queries copies owner sequence : UInt64)
    (reports : Array (Report UInt64)) (small : size ≤ 64)
    (rows : ∀ r ∈ reports.toList, r.cell.value.toNat = r.peer)
    (waiting : Native.select size queries copies owner sequence reports = size) :
    let config := Native.group size queries copies
    let id := Native.request owner sequence
    select config id reports.toList = none ∧
      (∀ r ∈ reports.toList, r.request = id) ∧ config.eligible (reports.toList.map (·.peer)) := by
  simp only [Native.select] at waiting
  split at waiting
  · rename_i best chosen
    obtain ⟨enough, member, _⟩ := selected chosen
    have known := (Bool.and_eq_true_iff.mp (Bool.and_eq_true_iff.mp enough).1).2
    have peer := List.contains_iff_mem.mp (List.all_eq_true.mp known best.peer
      (List.mem_map_of_mem member))
    have below : best.peer < size.toNat := List.mem_range.mp peer
    rw [← rows best member, waiting] at below
    exact False.elim (Nat.lt_irrefl _ below)
  · rename_i missed
    split at waiting
    · rename_i eligible
      obtain ⟨current, voters⟩ := Bool.and_eq_true_iff.mp eligible
      exact ⟨missed, fun r h => eq_of_beq (List.all_eq_true.mp current r h), voters⟩
    · rw [← waiting] at small
      exact False.elim ((by decide : ¬ (0xffff_ffff_ffff_ffff : UInt64) ≤ 64) small)

/-- A successful write-back establishes exactly the premise of `read_after`. -/
theorem acknowledged_iff (size queries copies owner sequence counter writer : UInt64)
    (acks : Array Ack) :
    Native.acknowledged size queries copies owner sequence counter writer acks = 0 ↔
      acknowledged (Native.group size queries copies) (Native.request owner sequence)
        (Native.tag counter writer) acks.toList = true := by
  simp only [Native.acknowledged]
  split
  · simp_all
  · split <;> simp_all

/-- A short batch already covers the requested tag at every responding server. -/
theorem waiting_for_copies (size queries copies owner sequence counter writer : UInt64)
    (acks : Array Ack)
    (waiting : Native.acknowledged size queries copies owner sequence counter writer acks = 2) :
    let config := Native.group size queries copies
    let id := Native.request owner sequence
    let tag := Native.tag counter writer
    acknowledged config id tag acks.toList = false ∧ config.eligible (acks.toList.map (·.peer)) ∧
      ∀ a ∈ acks.toList, a.request = id ∧ a.requested = tag ∧ tag ≤ a.saved := by
  simp only [Native.acknowledged] at waiting
  split at waiting
  · contradiction
  · rename_i short
    split at waiting
    · rename_i eligible
      obtain ⟨voters, covers⟩ := Bool.and_eq_true_iff.mp eligible
      exact ⟨Bool.eq_false_iff.mpr short, voters,
        fun a h => of_decide_eq_true (List.all_eq_true.mp covers a h)⟩
    · contradiction

/-- A wire counter round-trips exactly up to the last signed 64-bit
number. Zero signals that the next reservation would exceed it. -/
theorem successor_counter (counter writer reserved peer : UInt64) :
    (Native.successor counter reserved).toNat =
      let fresh := Tag.next (Native.tag counter writer) reserved.toNat peer.toNat
      if fresh.counter < 2^63 then fresh.counter else 0 := by
  by_cases fits : max counter.toNat reserved.toNat + 1 < 2^63 <;>
    simp only [Native.successor, Native.tag, Tag.next, fits, ite_true, ite_false]
  · rw [UInt64.toNat_ofNat', Nat.mod_eq_of_lt (by omega)]
  · rfl

/-- The host only compares bytes for equality. A changed tag means
that it must replace both the tag and the value before answering. -/
theorem install_bytes [DecidableEq α] (stored owner counter writer : UInt64) (old incoming : α) :
    Native.install stored owner counter writer (decide (old = incoming)) =
      let disk : Cell α := ⟨Native.tag stored owner, old⟩
      match disk.install ⟨Native.tag counter writer, incoming⟩ with
      | none => (2 : UInt8)
      | some saved => if saved.tag = disk.tag then 0 else 1 := by
  by_cases newer : Native.tag stored owner < Native.tag counter writer
  · simp [Native.install, Cell.install, newer]
  simp only [Native.install, Cell.install, ite_eq_right newer]
  by_cases equal : Native.tag stored owner = Native.tag counter writer <;>
    by_cases same : old = incoming <;> simp [same, equal]

private theorem next_image (config : Register) (before : Nat) (step : Step ByteArray)
    (generation : step.next.disk.generation = before + 1) (fits : step.next.disk.generation < 2^63) :
    let f := Native.frame config before step
    (Native.generation f).toNat = before + 1 ∧
    Native.save f = Record.image config step.next.site.peer step.next.disk := by
  have nonempty : (Record.image config step.next.site.peer step.next.disk).isEmpty = false := by
    simp [Record.image, Record.checksum, ByteArray.isEmpty, Record.word,
      Foundation.BigEndian.bytes_length]
  simp only [Native.frame, generation, Nat.succ_ne_self, ite_false, Native.generation,
    nonempty, Bool.false_eq_true, Native.save, and_true]
  rw [UInt64.toNat_ofNat', Nat.mod_eq_of_lt (by omega)]

/-- C gets the full next image on every admitted call, including an
immediate answer. Zero in the generation field means no save. -/
theorem start_image {f next : Native.Frame} {writing : Bool} {value : ByteArray}
    (ok : Native.start f writing value = .ok next) :
    (Native.generation next).toNat = f.step.next.disk.generation + 1 ∧
    Native.save next = Record.image f.config next.step.next.site.peer next.step.next.disk ∧
    next.step.next.disk.sequence = f.step.next.disk.sequence + 1 := by
  simp only [Native.start, bind, Except.bind] at ok
  split at ok
  · contradiction
  · rename_i step started
    obtain ⟨_, _, sequence, generation, fits⟩ := start_saved started
    cases ok
    obtain ⟨number, image⟩ := next_image f.config _ step generation fits
    exact ⟨number, image, sequence⟩

/-- Every incoming packet that changes the disk gives C the new
image to save before releasing an acknowledgment or forwarding a copy. -/
theorem deliver_image {f next : Native.Frame} {sender : UInt64} {data : ByteArray}
    (ok : Native.deliver f sender data = .ok next) (changed : next.step.next.disk ≠ f.step.next.disk) :
    (Native.generation next).toNat = f.step.next.disk.generation + 1 ∧
    Native.save next = Record.image f.config next.step.next.site.peer next.step.next.disk := by
  simp only [Native.deliver, bind, Except.bind, pure, Except.pure] at ok
  split at ok
  · split at ok
    · contradiction
    · rename_i step received
      cases ok
      obtain ⟨generation, fits⟩ := receive_saved received changed
      exact next_image f.config _ step generation fits
  · cases ok
    exact False.elim (changed rfl)

end QuorumKit.ABD.History
