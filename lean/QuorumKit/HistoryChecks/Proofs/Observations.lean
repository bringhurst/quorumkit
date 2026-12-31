import QuorumKit.HistoryChecks.Proofs.Replay
import QuorumKit.Specification.Append

/-!
# Can a retry or a read contradict a saved result?

Cut a passing recording after the save, then again at any later row.
The final conflict check covers both cuts. Use the first cut to locate
the record and the second to check the caller's observations. No facts
about the writer or the disk implementation enter this proof.
-/

namespace QuorumKit.HistoryChecks.AppendTrace
open Recording

variable {s t u : State} {item : Item} {args : List Nat}

/-- Each record carries its source line number. Keep the request ID and
absolute offset until the checker has compared all three fields. -/
def recordRow (entry : Nat × Item) : Row :=
  ⟨entry.1, "record", entry.2.position :: entry.2.request :: entry.2.value⟩

private def awaiting (items : List Item) : Phase :=
  if items.isEmpty then .idle else .reading items

-- The read header fixes the number of rows. A successful replay then
-- consumes one expected item at a time. A changed byte fails that row.
private theorem records_match {expected : List Item} {observed : List (Nat × Item)}
    (phase : s.phase = awaiting expected) (length : expected.length = observed.length)
    (ok : replay s (observed.map recordRow) = .ok t) : observed.map Prod.snd = expected := by
  induction observed generalizing s expected with
  | nil =>
    simp at length
    simp [length]
  | cons head tail ih =>
    obtain ⟨line, request, position, bytes⟩ := head
    cases expected with
    | nil => simp at length
    | cons first rest =>
      obtain ⟨key, offset, payload⟩ := first
      simp only [awaiting, List.isEmpty_cons, Bool.false_eq_true, ite_false] at phase
      simp only [List.length_cons, Nat.succ.injEq] at length
      simp only [replay, List.map_cons, List.foldlM_cons] at ok
      cases read : step s "record" (position :: request :: bytes) with
      | error reason =>
        simp only [recordRow, read] at ok
        contradiction
      | ok next =>
        simp only [recordRow, read] at ok
        simp [step, phase, checked, pure, Except.pure] at read
        obtain ⟨⟨rfl, rfl, rfl⟩, rfl⟩ := read
        exact congrArg (_ :: ·) (ih (by simp [awaiting]) length ok)

/-- A successful read has a header and one row per returned record.
The host numbers the rows before sending the recording. The framing
check runs before any of these comparisons. -/
def view (s : State) : Specification.LogView (List Nat) where
  log := s.log
  start := s.start
  history := s.records.map fun row => (row.request, row.value)
  lookup key bytes := do
    let saved ← s.records.find? (·.request == key)
    guard (saved.value = bytes)
    return ⟨s.log, saved.position⟩
  reads offset count page := ∃ rows : List (Nat × Item), ∃ during after,
    s.phase = .barrier ∧ step s "fresh" [s.log, offset, count, rows.length] = .ok during ∧
    replay during (rows.map recordRow) = .ok after ∧ page = rows.map (fun row => row.2.value)
  expired offset start := idle s "expired" [s.log, offset, start] = .ok s

private theorem page {offset count : Nat} {data : List (List Nat)} (read : (view s).reads offset count data) :
    data = ((s.records.drop offset).take count).map (·.value) := by
  obtain ⟨rows, during, after, barrier, header, observed, rfl⟩ := read
  simp only [step, barrier, checked, beq_self_eq_true, true_and] at header
  unfold fresh at header
  split at header <;> try contradiction
  dsimp only at header
  split at header <;> try contradiction
  rename_i length
  cases header
  have matched := records_match (expected := (s.records.drop offset).take count) rfl
    (Decidable.not_not.mp length) observed
  rw [← matched, List.map_map]
  rfl

-- The checker has three gates: a valid assignment, a successful replay
-- and the final conflict check. Only the last branch returns pass.
private theorem passes {log generation writer : Nat} {copies : List Nat} {events : List Row}
    (ok : appends ⟨1, "open", log :: 0 :: generation :: writer :: copies⟩ events = .pass) :
    ∃ final, replay { log, active := ⟨0, generation, writer, copies, 0⟩ } events = .ok final ∧
      finish final = .ok () := by
  simp [appends] at ok
  split at ok <;> try contradiction
  split at ok <;> try contradiction
  split at ok <;> try contradiction
  rename_i run _ _ finished
  exact ⟨_, run, finished⟩

/-- Every occurrence of a saved ID agrees with the first hit. The
checker compares all pairs at the end, including expired entries. -/
private theorem found (member : item ∈ s.records) (grows : s.records <+: t.records)
    (complete : finish t = .ok ()) : s.records.find? (·.request == item.request) = some item := by
  cases hit : s.records.find? (·.request == item.request) with
  | none => exact False.elim ((List.find?_eq_none.mp hit) item member (by simp))
  | some row =>
    have same : row.request = item.request := by simpa using List.find?_some hit
    have agree := ((finish_iff t).mp complete).2 row (grows.subset (List.mem_of_find?_eq_some hit))
      item (grows.subset member)
    obtain ⟨position, bytes⟩ := agree.1 same
    cases row
    cases item
    simp_all only

private theorem saved_at (recorded : save s item args = .ok t) :
    t.records[item.position]? = some item := by
  simp [save, checked, pure, Except.pure] at recorded
  obtain ⟨⟨_, position⟩, rfl⟩ := recorded
  simp [position]

private theorem follows (saved : s.records[item.position]? = some item) (same : t.log = s.log)
    (extendsLog : s.records <+: t.records) (start : s.start ≤ t.start)
    (suffix : t.records <+: u.records) (complete : finish u = .ok ()) :
    Specification.AppendGuarantee ⟨item.request, ⟨s.log, item.position⟩⟩ item.value (view s) (view t) := by
  -- The saved row occurs at all three cuts. The final conflict check
  -- therefore identifies the lookup at the middle cut.
  have hit := found (extendsLog.subset (List.mem_of_getElem? saved)) suffix complete

  refine ⟨⟨rfl, same⟩, ?_, List.IsPrefix.map _ extendsLog, start, ?_, ?_, ?_⟩
  · simp [view, saved]
  · intro bytes pos
    by_cases equal : bytes = item.value
    · simp [view, hit, guard, same, equal, eq_comm]
    · simp [view, hit, guard, Ne.symm equal, equal, failure]
  · intro offset count data read i requested address
    -- Translate the page index to the absolute position. The suffix
    -- starts after the saved item, so the lookup sees its original bytes.
    rw [page read, List.getElem?_map, List.getElem?_take_of_lt requested, List.getElem?_drop, address]
    obtain ⟨rest, equal⟩ := extendsLog
    rw [← equal, List.getElem?_append_left (List.getElem?_eq_some_iff.mp saved).choose, saved]
    rfl
  · intro cursor
    simp [view, idle, checked, pure, Except.pure]

/-- The result belongs to a save row after a commit. Starting at that
cut, the same argument applies at any later row, including a read in
progress or a crash between the first fence and the seal. -/
theorem guarantee {log generation writer : Nat} {copies : List Nat} {before middle rest : List Row}
    {line : Nat} (passed : appends ⟨1, "open", log :: 0 :: generation :: writer :: copies⟩
      (before ++ [⟨line, "save", args⟩] ++ middle ++ rest) = .pass)
    (commit : replay { log, active := ⟨0, generation, writer, copies, 0⟩ } before = .ok s)
    (pending : s.phase = .committed item) (saved : step s "save" args = .ok t)
    (later : replay t middle = .ok u) :
    Specification.AppendGuarantee ⟨item.request, ⟨log, item.position⟩⟩ item.value (view t) (view u) := by
  let initial : State := { log, active := ⟨0, generation, writer, copies, 0⟩ }
  let row : Row := ⟨line, "save", args⟩
  have atSave : replay initial (before ++ [row]) = .ok t := by
    rw [replay_append commit]
    simp [replay, row, saved]

  have atLater : replay initial (before ++ [row] ++ middle) = .ok u := by
    rw [replay_append atSave]
    exact later

  -- The final check can rule out an ambiguous lookup at an earlier cut
  -- because the saved table only grows, even when the log start moves.
  obtain ⟨final, run, complete⟩ := passes passed
  rw [replay_append atLater] at run

  have opening : replay initial [] = .ok initial := rfl
  have origin : t.log = log := (replay_prefix rfl opening atSave).1
  obtain ⟨same, extendsLog, start⟩ := replay_prefix rfl atSave later
  obtain ⟨_, suffix, _⟩ := replay_prefix rfl atLater run

  simp [step, pending, checked] at saved
  simpa only [origin] using follows (saved_at saved) same extendsLog start suffix complete

/-- The lookup in the contract governs the actual call and reply rows.
A retry can arrive on a new stream. It must go straight to delivery. -/
theorem retry_reply {result : Specification.AppendResult} {payload bytes : List Nat}
    {issued : Specification.LogView (List Nat)} {stream sequence key log offset : Nat}
    (promise : Specification.AppendGuarantee result payload issued (view s)) (ready : s.phase = .idle)
    (retry : step s "call" (stream :: sequence :: result.request :: bytes) = .ok t)
    (reply : step t "reply" [key, log, offset] = .ok u) :
    bytes = payload ∧ key = result.request ∧ ⟨log, offset⟩ = result.position := by
  have known := (promise.retry payload result.position).mpr ⟨rfl, rfl⟩
  cases found : s.records.find? (·.request == result.request) with
  | none => simp [view, found] at known
  | some item =>
    have same : item.request = result.request := by simpa using List.find?_some found
    simp [view, found, guard, Option.bind_eq_some_iff] at known
    simp [step, ready, idle, call, found, checked, pure, Except.pure] at retry
    obtain ⟨_, _, bytesMatch, stored⟩ := retry
    cases stored

    -- The delivery phase fixes the key, log ID and position. The
    -- stream sequence was checked separately when the retry arrived.
    simp [step, checked, pure, Except.pure] at reply
    obtain ⟨⟨rfl, rfl, rfl⟩, _⟩ := reply
    exact ⟨bytesMatch.symm.trans known.1, same, known.2⟩

end QuorumKit.HistoryChecks.AppendTrace
