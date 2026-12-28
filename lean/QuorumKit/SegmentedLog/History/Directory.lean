import QuorumKit.SegmentedLog.Directory
import QuorumKit.SegmentedLog.History.Seal

/-!
# Can a new coordinator publish a shorter length?

After a seal of seven, a late report might name six records. Every
later committed entry must still show seven. Recovery reads the same
sequence of committed entries. The proof assumes that service order.
-/

namespace QuorumKit.SegmentedLog.History

variable {Value : Type} [DecidableEq Value] {segment : Segment} {entry : Entry Value} {data : List Value}

/-- A crash can leave the caller unsure how many commands took effect. -/
inductive Later (segment : Segment) (first : Entry Value) : Entry Value → Prop where
  | now : Later segment first first
  | step {entry : Entry Value} (prior : Later segment first entry) (expected : Segment) (change : Change Value) :
      Later segment first (entry.apply segment expected change)

/-- Opening a successor is the only possible change to a closed entry. -/
theorem sealed {next : Option Segment} (later : Later segment (.sealed data next) entry) :
    ∃ last, entry = .sealed data last ∧ (next = none ∨ last = next) := by
  induction later with
  | now => exact ⟨_, rfl, .inr rfl⟩
  | step _ expected change prior =>
    obtain ⟨last, rfl, same⟩ := prior
    cases last <;> cases change <;> simp [Entry.apply] <;> try exact same

    -- A roll can succeed only when no successor exists yet.
    have empty : next = none := same.elim id Eq.symm
    split
    · split <;> exact ⟨_, rfl, .inl empty⟩
    · exact ⟨_, rfl, same⟩

/-- A second commitment cannot change either the length or the bytes. -/
theorem unique {first second : Option Segment} {other : List Value}
    (later : Later segment (.sealed data first) (.sealed other second)) : data = other := by
  obtain ⟨_, unchanged, _⟩ := sealed later
  exact (Entry.sealed.inj unchanged).1.symm

theorem opened {first last : Segment} {other : List Value}
    (later : Later segment (.sealed data (some first)) (.sealed other (some last))) : first = last := by
  obtain ⟨_, equal, unchanged | rfl⟩ := sealed later
  · contradiction
  · exact (Option.some.inj (Entry.sealed.inj equal).2).symm

theorem contiguous {next expected : Segment} {writer : Nat} {copies : List Nat}
    (step : (Entry.sealed data none).apply segment expected (.roll writer copies) =
      .sealed data (some next)) :
    next.start = segment.start + data.length ∧ next.lineage = segment.lineage ∧ next.number = segment.number + 1 := by
  simp only [Entry.apply] at step
  split at step
  · split at step <;> simp at step
    subst next
    exact ⟨rfl, rfl, rfl⟩
  · simp at step

omit [DecidableEq Value] in
/-- Each fresh reader needs the host's read barrier and an intact prefix
of this writer's sequence. A lagging reader gets no answer. -/
theorem fresh {writerState : Writer segment Value} {peer : Nat} {disk : Disk segment peer Value} {current : Segment}
    (intact : disk.saved <+: writerState.issued) (readOk : disk.freshTail current entry writerState = some data) :
    current = segment ∧ entry = .active ∧ data = writerState.issued.take writerState.committed := by
  cases entry <;> simp only [Disk.freshTail, reduceCtorEq] at readOk
  split at readOk <;> simp at readOk
  rename_i valid
  obtain ⟨same, _, _, _, fits⟩ := valid
  obtain ⟨tail, equal⟩ := intact
  exact ⟨same, rfl, by rw [← readOk, ← equal, List.take_append_of_le_length fits]⟩

/-- Any disk that passes verification returns the same closed prefix. -/
theorem verified {copy result : List Value} {next : Option Segment}
    (readOk : (Entry.sealed data next).readSeal copy = some result) : result = data := by
  simp only [Entry.readSeal] at readOk
  split at readOk <;> simp at readOk
  rename_i fits
  exact readOk.symm.trans (List.prefix_iff_eq_take.mp (List.isPrefixOf_iff_prefix.mp fits)).symm

/-- The new reader can use any replacement disk that passes verification.
The directory can go through any number of calls and restarts first. -/
theorem acknowledged_read {writerState : Writer segment Value} {disks : ∀ peer, Disk segment peer Value}
    {replies : Nat → List Ack} {fences : Nat → List (Report Value)} {reports : List (Report Value)}
    {expected : Segment} {copy result : List Value}
    (runs : ∀ peer ∈ segment.copies, Run writerState.issued (disks peer) (replies peer) (fences peer))
    (heard : Backed writerState fun ack => ack ∈ replies ack.sender)
    (sent : ∀ report ∈ reports, report ∈ fences report.sender)
    (published : (Entry.closing.apply segment expected (.publish reports)) = .sealed data none)
    (later : Later segment (.sealed data none) entry) (read : entry.readSeal copy = some result) :
    writerState.issued.take writerState.committed <+: result := by
  obtain ⟨_, rfl, _⟩ := sealed later
  rw [verified read]

  simp only [Entry.apply] at published
  split at published
  · rename_i valid
    split at published <;> simp at published
    rename_i picked
    subst data
    exact survives valid.2 runs heard sent picked
  · contradiction

end QuorumKit.SegmentedLog.History
