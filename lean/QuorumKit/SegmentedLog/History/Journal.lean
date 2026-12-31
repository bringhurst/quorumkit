import QuorumKit.SegmentedLog.History.AppendResults
import QuorumKit.SegmentedLog.History.Requests
import QuorumKit.SegmentedLog.History.Read
import QuorumKit.SegmentedLog.Journal

/-!
# Does a retry still name the bytes the replicas saved?

First trace the committed frame back to every replica. Then follow the
saved result through later commits and changes to the log start. The
result book counts from zero. Translate to a consumer's offset only at
the read, after checking which segments have expired.
-/

namespace QuorumKit.SegmentedLog.History

variable {Value : Type} {segment : Segment} {writer : Writer segment (AppendRecord Value)}
  {book next last : Journal Value} {index : Nat} {item : AppendRecord Value}

/-- Keep the evidence for each successful save together. The index in an
ACK is local to the segment. The retry uses an absolute log position. -/
structure Committed (book next : Journal Value) (writer : Writer segment (AppendRecord Value))
    (index : Nat) (item : AppendRecord Value) : Prop where
  valid : segment.valid
  covered : index < writer.committed
  frame : writer.issued[index]? = some item
  address : item.position = segment.address index
  offset : item.position.offset = book.results.length
  origin : item.position.lineage = book.first.lineage
  saved : record book.results item = some next.results
  same : next.first = book.first
  extendsBook : next.results = item :: book.results

theorem committed_frame (step : book.commit writer index = some (next, item)) :
    Committed book next writer index item := by
  simp [Journal.commit, Journal.applyFrame, guard, Option.bind_eq_some_iff] at step
  obtain ⟨covered, frame, issued, after, ⟨⟨origin, _⟩, ⟨address, offset⟩, saved, recorded, rfl⟩, rfl, rfl⟩ := step

  have valid : segment.valid := by
    by_cases valid : segment.valid
    · exact valid
    · simp [Writer.committed, valid] at covered

  refine ⟨valid, covered, issued, address, offset, ?_, recorded, rfl, (History.recorded recorded).1⟩
  rw [address]
  exact origin

/-- A replica replaying a committed frame can reconstruct the exact
journal update from the frame alone. Only admission needs the ACKs. -/
theorem replay_frame (step : book.commit writer index = some (next, item)) :
    book.applyFrame segment index item = some next := by
  simp [Journal.commit, Option.bind_eq_some_iff] at step
  obtain ⟨_, _, _, _, replay, rfl, rfl⟩ := step
  exact replay

/-- Even a lost reply has a durable witness at each assigned replica.
The host authenticates the ACK sender and the frames delivered to it. -/
theorem Committed.recovered (fact : Committed book next writer index item)
    {peer : Nat} {disk : Disk segment peer (AppendRecord Value)} {sent : Nat → List Ack}
    {reports : List (Report (AppendRecord Value))} (member : peer ∈ segment.copies)
    (run : Run writer.issued disk (sent peer) reports)
    (heard : Backed writer fun ack => ack ∈ sent ack.sender) :
    disk.recover.saved[index]? = some item := by
  obtain ⟨suffix, equal⟩ := run.committed fact.valid member heard
  have fits := ((committed_iff (writerState := writer) fact.valid _).mp (Nat.le_refl _)).1

  -- The frame lies to the left of any suffix added after the ACK.
  rw [← equal, List.getElem?_append_left, List.getElem?_take_of_lt fact.covered, fact.frame]
  simpa [List.length_take, Nat.min_eq_left fits] using fact.covered

variable [DecidableEq Value] {entry : Entry (AppendRecord Value)}

/-- Advancing the first segment only drops a prefix. The number of
positions already used and the answers to retries stay on disk. -/
theorem expire_prefix (step : book.expire segment entry = some next) :
    next.results = book.results ∧ next.first.lineage = book.first.lineage ∧
    book.first.start ≤ next.first.start ∧ next.first.start ≤ next.results.length ∧
    next.live = book.live.drop (next.first.start - book.first.start) := by
  cases entry with
  | active | closing => simp [Journal.expire] at step
  | sealed records link =>
    cases link with
    | none => simp [Journal.expire] at step
    | some successor =>
      simp [Journal.expire, guard, Option.bind_eq_some_iff] at step
      obtain ⟨⟨rfl, origin, _⟩, ⟨start, fits⟩, _, _, _, rfl⟩ := step
      refine ⟨rfl, origin, by simp [start], fits, ?_⟩
      simp [Journal.live, start, List.drop_drop]

/-- Reaching the active segment requires its exact assignment. An
older link at the same log offset cannot replace its writer or roster. -/
theorem expire_assignment (step : book.expire segment entry = some next) :
    next.first.valid ∧ next.first.generation = book.first.generation ∧
    (next.first.number = book.active.number → next.first = book.active) := by
  unfold Journal.expire at step
  split at step <;> try contradiction
  simp [guard, Option.bind_eq_some_iff] at step
  obtain ⟨⟨rfl, _⟩, _, ⟨valid, same⟩, current, _, rfl⟩ := step
  exact ⟨valid, same, current⟩

/-- A partition that installed the successor refuses even a delayed
frame with the next unused offset and the correct log ID. -/
theorem roll_fences (step : book.roll segment entry = some next) :
    next.first = book.first ∧ next.results = book.results ∧
    next.active.number = segment.number + 1 ∧
    ∀ (writer : Writer segment (AppendRecord Value)) (index : Nat), next.commit writer index = none := by
  cases entry with
  | active | closing => simp [Journal.roll] at step
  | sealed records link =>
    cases link with
    | none => simp [Journal.roll] at step
    | some successor =>
      simp [Journal.roll, guard, Option.bind_eq_some_iff] at step
      obtain ⟨_, follows, _, _, rfl⟩ := step
      have number : successor.number = segment.number + 1 := congrArg Segment.number follows
      have newer : segment ≠ successor := by
        intro same
        rw [same] at number
        omega
      simp [number, Journal.commit, Journal.applyFrame, guard, Option.bind_eq_some_iff, newer]

/-- A crash can leave any committed prefix. Reopening that prefix or
moving the complete image makes no journal edit. -/
inductive Continues (book : Journal Value) : Journal Value → Prop where
  | now : Continues book book
  | save {prior next : Journal Value} {segment : Segment} {writer : Writer segment (AppendRecord Value)}
      {index : Nat} {item : AppendRecord Value} (before : Continues book prior)
      (step : prior.commit writer index = some (next, item)) : Continues book next
  | roll {prior next : Journal Value} {segment : Segment} {entry : Entry (AppendRecord Value)}
      (before : Continues book prior) (step : prior.roll segment entry = some next) : Continues book next
  | expire {prior next : Journal Value} {segment : Segment} {entry : Entry (AppendRecord Value)}
      (before : Continues book prior) (step : prior.expire segment entry = some next) : Continues book next

/-- Induct over the committed edits. The new record goes on the right of
logical history and on the left of the lookup list. A trim changes neither. -/
theorem Continues.preserves (later : Continues next last) (fact : Committed book next writer index item) :
    item ∈ last.results ∧ item.position.lineage = last.first.lineage ∧
    last.results.reverse[item.position.offset]? = some item ∧
    ∀ payload, retry last.results (some item.request) payload =
      if item.value = payload then .committed item.position else .conflict := by
  induction later with
  | now =>
    rw [fact.extendsBook, fact.same]
    refine ⟨List.mem_cons_self, fact.origin, ?_, ?_⟩
    · simp [fact.offset]
    · intro payload
      simp [retry]
  | save _ step ih =>
    obtain ⟨member, origin, atOffset, answer⟩ := ih
    have appended := committed_frame step
    have visible := (List.getElem?_eq_some_iff.mp atOffset).choose

    refine ⟨?_, origin.trans (congrArg Segment.lineage appended.same.symm), ?_, ?_⟩
    · rw [appended.extendsBook]
      exact List.mem_cons_of_mem _ member
    · rw [appended.extendsBook, List.reverse_cons, List.getElem?_append_left visible, atOffset]
    · intro payload
      exact (prior_result appended.saved member payload).trans (answer payload)
  | roll _ step ih =>
    obtain ⟨first, same, _⟩ := roll_fences step
    rwa [first, same]
  | expire _ step ih =>
    obtain ⟨same, origin, _⟩ := expire_prefix step
    rwa [same, origin]

/-- A later commitment uses a fresh offset even after all the earlier
segments expire. The length in the saved image never drops. -/
theorem Continues.consistent (later : Continues next last) (fact : Committed book next writer index item)
    {after : Journal Value} {other : Segment} {leader : Writer other (AppendRecord Value)}
    {i : Nat} {newItem : AppendRecord Value} (saved : last.commit leader i = some (after, newItem)) :
    Specification.AppendResults.Consistent item.request newItem.request item.position newItem.position
      item.value newItem.value ∧ item.position.offset < newItem.position.offset := by
  have fresh := committed_frame saved
  obtain ⟨member, _, atOffset, _⟩ := later.preserves fact
  obtain ⟨different, unused⟩ := (recorded fresh.saved).2 _ member

  -- A surviving result witnesses a slot strictly before the next one.
  refine ⟨⟨fun same => False.elim (different same), fun same => False.elim (unused same)⟩, ?_⟩
  rw [fresh.offset]
  simpa using (List.getElem?_eq_some_iff.mp atOffset).choose

/-- Connect a serving copy to the retry result. The pages can come from
several segments. The host reads from one metadata view, verifies each
seal and uses a read barrier for the active page. -/
theorem Continues.served (later : Continues next last) (fact : Committed book next writer index item)
    {pages : List (Page (AppendRecord Value))} {offset count i : Nat} {values : List (AppendRecord Value)}
    (complete : Page.collect last.first pages = some last.live)
    (served : read last.first pages offset count = .records values)
    (position : offset + i = item.position.offset) (requested : i < count) :
    values[i]? = some item := by
  have atOffset := (later.preserves fact).2.2.1
  unfold read at served
  rw [complete] at served
  split at served <;> try contradiction
  rename_i live
  simp only at served
  split at served <;> cases served

  rw [List.getElem?_take_of_lt requested, List.getElem?_drop, Journal.live, List.getElem?_drop]
  -- The live read starts at or beyond the first segment. Both index
  -- translations therefore cancel without losing anything to subtraction.
  rw [show last.first.start + (offset - last.first.start + i) = item.position.offset by omega]
  exact atOffset

end QuorumKit.SegmentedLog.History
