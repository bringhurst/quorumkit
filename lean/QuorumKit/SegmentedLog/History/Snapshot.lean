import QuorumKit.SegmentedLog.History.Batch
import QuorumKit.SegmentedLog.History.Journal
import QuorumKit.SegmentedLog.Snapshot

/-!
# Does recovery preserve the fence and the saved results?

Relate the commands on disk to the decisions made while the group was
running. First prove that one command reconstructs the same journal.
Induct on the committed suffix, then discard any old entries still on
disk before the cut. The recovered state includes the application index,
the current writer, the stop bit and the results of expired records.
-/

namespace QuorumKit.SegmentedLog.Snapshot
open Batch (Bytes Record)
open History (Continues)

variable {s next last : State} {image : Image} {cmd : Command} {entries : List Command}

/-- The trusted manifest includes both the number of records and their
byte length. Reuse the frame round trip even when a payload is empty. -/
theorem restored (saved : capture s = some image) : restore image = some s := by
  simp [capture, guard, Option.bind_eq_some_iff] at saved
  obtain ⟨checked, data, packed, rfl⟩ := saved
  simp [restore, guard, Batch.read_batch packed, checked]

/-- The last frame in a full snapshot names offset zero. Reversing the
saved table puts even expired records back at their absolute positions. -/
theorem restored_positions (opened : restore image = some s) :
    s.book.first.valid ∧ s.book.active.valid ∧ s.book.first.lineage = s.book.active.lineage ∧
    (s.book.first.number = s.book.active.number → s.book.first = s.book.active) ∧
    (s.book.results.map AppendRecord.request).Nodup ∧
    ∀ (i : Nat) (item : Record), s.book.results.reverse[i]? = some item → item.position = ⟨s.book.first.lineage, i⟩ := by
  simp [restore, guard, Option.bind_eq_some_iff] at opened
  obtain ⟨_, results, _, checked, rfl⟩ := opened
  simp only [valid, Bool.and_eq_true, decide_eq_true_eq] at checked
  obtain ⟨⟨⟨first, active⟩, origin, _, _, same, _, _⟩, placed⟩ := checked
  obtain ⟨unique, positions⟩ := Batch.ordered_positions placed
  -- Reversing the request list preserves uniqueness.
  rw [List.map_reverse] at unique
  exact ⟨first, active, origin, same, (List.reverse_perm _).nodup unique, by simpa using positions⟩

/-- Evidence for each live transition. The host authenticates the source
of the stop and the two directory decisions. An append has to pass the
writer's checks before its command can enter this history. -/
inductive Chosen (s : State) : Command → State → Prop where
  | append {source : Segment} {writer : Writer source Record} {index : Nat} {item : Record}
      {book : Journal Bytes} (openForWrites : s.fenced = false)
      (save : s.book.commit writer index = some (book, item)) :
      Chosen s ⟨s.applied + 1, .append source index item⟩ ⟨s.applied + 1, book, false⟩
  | stop : Chosen s ⟨s.applied + 1, .stop s.book.active⟩ ⟨s.applied + 1, s.book, true⟩
  | roll {source : Segment} {decision : Entry Record} {book : Journal Bytes} (stopped : s.fenced = true)
      (link : s.book.roll source decision = some book) :
      Chosen s ⟨s.applied + 1, .roll source decision⟩ ⟨s.applied + 1, book, false⟩
  | expire {source : Segment} {decision : Entry Record} {book : Journal Bytes}
      (trim : s.book.expire source decision = some book) :
      Chosen s ⟨s.applied + 1, .expire source decision⟩ ⟨s.applied + 1, book, s.fenced⟩

theorem Chosen.exec (chosen : Chosen s cmd next) : s.apply cmd = some next := by
  cases chosen with
  | append allowed save => simp [State.apply, guard, allowed, History.replay_frame save]
  | stop => simp [State.apply, guard]
  | roll stopped link => simp [State.apply, guard, stopped, link]
  | expire trim => simp [State.apply, guard, trim]

/-- A saved stop changes admission without editing any earlier answer. -/
theorem Chosen.continues {initial : Journal Bytes} (chosen : Chosen s cmd next)
    (prior : Continues initial s.book) : Continues initial next.book := by
  cases chosen with
  | append _ save => exact .save prior save
  | stop => exact prior
  | roll _ link => exact .roll prior link
  | expire trim => exact .expire prior trim

inductive Run : State → List Command → State → Prop where
  | done {initial : State} : Run initial [] initial
  | step {before after final : State} {entry : Command} {rest : List Command}
      (chosen : Chosen before entry after) (tail : Run after rest final) : Run before (entry :: rest) final

/-- The serialized order matters. Each slot receives the state reached
by its predecessor, so the replay never needs an ACK from a dead leader. -/
theorem Run.replay (run : Run s entries last) : entries.foldlM State.apply s = some last := by
  induction run with
  | done => rfl
  | step chosen _ ih => simp [List.foldlM_cons, chosen.exec, ih]

theorem Run.continues {initial : Journal Bytes} (run : Run s entries last)
    (prior : Continues initial s.book) : Continues initial last.book := by
  induction run with
  | done => exact prior
  | step chosen _ ih => exact ih (chosen.continues prior)

private theorem skip (run : Run s entries last) {old : List Command}
    (included : ∀ c ∈ old, c.slot ≤ s.applied) :
    (old ++ entries).dropWhile (fun c => decide (c.slot ≤ s.applied)) = entries := by
  induction old with
  | nil =>
    -- With no old slots left, the very first new slot fails the skip test.
    cases run with
    | done => rfl
    | step chosen _ => cases chosen <;> simp
  | cons c rest ih =>
    have past := included c List.mem_cons_self
    simp [past, ih (fun x h => included x (List.mem_cons_of_mem _ h))]

/-- Truncation can stop anywhere in the old prefix. Every surviving old
slot is at or below `applied`. The next command must be one greater. -/
theorem Run.reopened (run : Run s entries last) (saved : capture s = some image)
    {old : List Command} (included : ∀ c ∈ old, c.slot ≤ s.applied) :
    reopen s.book.first.lineage last.applied image (old ++ entries) = some last := by
  simp [reopen, guard, restored saved, skip run included, run.replay]

/-- A retry after restart still names the original bytes. The prefix
before the snapshot can include a roll, a stop or any number of trims. -/
theorem Run.retry {source : Segment} {writer : Writer source Record} {index : Nat} {item : Record}
    {before committed : Journal Bytes} (run : Run s entries last)
    (save : before.commit writer index = some (committed, item)) (prior : Continues committed s.book)
    (saved : capture s = some image) {old : List Command} (included : ∀ c ∈ old, c.slot ≤ s.applied) :
    ∃ loaded, reopen s.book.first.lineage last.applied image (old ++ entries) = some loaded ∧
      SegmentedLog.retry loaded.book.results (some item.request) item.value = .committed item.position := by
  refine ⟨last, run.reopened saved included, ?_⟩
  have answer := ((run.continues prior).preserves (History.committed_frame save)).2.2.2 item.value
  simpa using answer

end QuorumKit.SegmentedLog.Snapshot
