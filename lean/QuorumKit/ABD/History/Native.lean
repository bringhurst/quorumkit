import QuorumKit.ABD.Native

/-!
# Does selecting a peer select the right bytes?

Bo sees two replies with the same tag. Look up the name in the row the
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
  unfold Native.select at success ⊢
  cases chosen : select (Native.group size queries copies) (Native.request owner sequence) reports.toList with
  | none => simp [chosen] at success
  | some best =>
    refine ⟨best, rfl, ?_, rfl⟩
    simp only [select, List.all_map, List.map_map, Function.comp_def, highest_lookup, lookup]
    unfold select at chosen
    split at chosen
    · rename_i enough
      rw [ite_eq_left enough, chosen]
      rfl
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

end QuorumKit.ABD.History
