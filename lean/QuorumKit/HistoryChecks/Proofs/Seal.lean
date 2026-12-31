import QuorumKit.HistoryChecks.Proofs.Replay

/-!
# Which disk let the coordinator seal the segment?

Follow the two lists in a roll. Each fence needs a row from an assigned
disk. Each report needs an earlier fence and a place in the current
coordinator's inbox. A crash empties only the second list. At the seal,
use one report to recover both rows and the final record count.
-/

namespace QuorumKit.HistoryChecks.AppendTrace
open Recording Specification.AppendResults

/-- The disk saved its fence before the report. The coordinator received
that report after its last crash. Both rows name the same operation,
segment, disk and segment-local count. -/
def CurrentReport (rows : List Row) (op segment peer count : Nat) : Prop :=
  ∃ before line after, rows = before ++ ⟨line, "report", [op, segment, peer, count]⟩ :: after ∧
    (∃ saved, Row.mk saved "fence" [op, segment, peer, count] ∈ before) ∧
    ∀ row ∈ after, row.kind ≠ "crash"

variable {rows : List Row} {row : Row} {op segment peer count : Nat}

private theorem CurrentReport.keep (source : CurrentReport rows op segment peer count)
    (up : row.kind ≠ "crash") : CurrentReport (rows ++ [row]) op segment peer count := by
  obtain ⟨before, line, after, rfl, saved, alive⟩ := source
  refine ⟨before, line, after ++ [row], by simp, saved, ?_⟩
  intro event member
  rcases List.mem_append.mp member with old | latest
  · exact alive event old
  · obtain rfl := List.mem_singleton.mp latest
    exact up

private structure Sources (rows : List Row) (a : Assignment) (op count : Nat)
    (fences reports : List Nat) : Prop where
  disk : ∀ id ∈ fences, id ∈ a.copies ∧ ∃ line, Row.mk line "fence" [op, a.number, id, count] ∈ rows
  inbox : ∀ id ∈ reports, id ∈ fences ∧ CurrentReport rows op a.number id count

variable {a : Assignment} {fences reports : List Nat}

private theorem Sources.keep (prior : Sources rows a op count fences reports)
    (up : row.kind ≠ "crash") : Sources (rows ++ [row]) a op count fences reports := by
  constructor
  · intro id member
    obtain ⟨assigned, line, saved⟩ := prior.disk id member
    exact ⟨assigned, line, List.mem_append_left _ saved⟩
  · intro id member
    obtain ⟨saved, current⟩ := prior.inbox id member
    exact ⟨saved, current.keep up⟩

private def Supported (rows : List Row) (s : State) : Prop :=
  match s.phase with
  | .moving m => Sources rows s.active m.operation (s.records.length - s.active.start) m.fences m.reports
  | _ => True

variable {s t : State} {m : Move}

private theorem roll (prior : Sources rows s.active m.operation (s.records.length - s.active.start)
    m.fences m.reports) (ok : move s m row.kind row.args = .ok t) : Supported (rows ++ [row]) t := by
  obtain ⟨line, kind, args⟩ := row
  simp only [move] at ok
  split at ok
  · simp [checked, pure, Except.pure] at ok
    obtain ⟨⟨rfl, _⟩, rfl⟩ := ok
    exact prior.keep (by simp)

  split at ok <;> simp [checked, pure, Except.pure] at ok
  · -- A coordinator crash leaves durable fences in place. No report
    -- survives, even when a disk sent it just before the crash.
    obtain ⟨_, rfl⟩ := ok
    refine ⟨?_, by simp⟩
    intro id member
    obtain ⟨assigned, saved, present⟩ := prior.disk id member
    exact ⟨assigned, saved, List.mem_append_left _ present⟩
  · obtain ⟨⟨⟨⟨⟨_, rfl⟩, rfl⟩, assigned⟩, rfl⟩, rfl⟩ := ok
    rename_i peer _
    have kept := prior.keep (row := ⟨line, "fence", [m.operation, s.active.number, peer,
      s.records.length - s.active.start]⟩) (by simp)
    constructor
    · intro id member
      rcases List.mem_cons.mp member with rfl | old
      · exact ⟨assigned, line, by simp⟩
      · exact kept.disk id old
    · intro id member
      obtain ⟨saved, current⟩ := kept.inbox id member
      exact ⟨List.mem_cons_of_mem _ saved, current⟩
  · -- The report names a disk in the fence list. Use the witness from
    -- the old prefix, so the new row cannot serve as its own fence.
    obtain ⟨⟨⟨⟨⟨_, rfl⟩, rfl⟩, saved⟩, rfl⟩, rfl⟩ := ok
    rename_i peer _
    have kept := prior.keep (row := ⟨line, "report", [m.operation, s.active.number, peer,
      s.records.length - s.active.start]⟩) (by simp)
    refine ⟨kept.disk, ?_⟩
    intro id member
    rcases List.mem_cons.mp member with rfl | old
    · exact ⟨saved, rows, line, [], rfl, (prior.disk _ saved).2, by simp⟩
    · exact kept.inbox id old
  · obtain ⟨_, rfl⟩ := ok
    exact prior.keep (by simp)
  · obtain ⟨_, _, rfl⟩ := ok
    exact prior.keep (by simp)
  · obtain ⟨_, rfl⟩ := ok
    exact True.intro

-- Only an intent can start a roll. It starts with no fences and no
-- reports, even if an earlier roll named the same operation number.
private theorem next (prior : Supported rows s) (ok : step s row.kind row.args = .ok t) :
    Supported (rows ++ [row]) t := by
  cases phase : s.phase <;> simp only [step, phase] at ok
  case moving =>
    simp only [Supported, phase] at prior
    exact roll prior ok
  case idle =>
    unfold idle at ok
    split at ok
    · unfold call at ok
      simp only [checked] at ok
      obtain ⟨_, _, accepted⟩ := ok
      split at accepted <;> simp only [pure, Except.pure, bind, Except.bind] at accepted
      · split at accepted <;> try contradiction
        cases accepted
        exact True.intro
      · cases accepted
        exact True.intro
    · simp only [beginMove, checked, pure, Except.pure, Except.ok.injEq] at ok
      obtain ⟨_, rfl⟩ := ok
      exact ⟨by simp, by simp⟩
    -- Expiration and observations of the old writer leave the host idle.
    all_goals try split at ok
    all_goals
      simp only [checked, pure, Except.pure, Except.ok.injEq, throw, MonadExcept.throw] at ok
      first | contradiction | obtain ⟨_, rfl⟩ := ok; simp [Supported, phase]
  case writing =>
    unfold replicate at ok
    split at ok <;> simp only [checked, pure, Except.pure, Except.ok.injEq, throw, MonadExcept.throw] at ok
    · obtain ⟨_, _, rfl⟩ := ok
      exact True.intro
    · obtain ⟨_, rfl⟩ := ok
      exact True.intro
    · unfold commit at ok
      split at ok <;> try contradiction
      split at ok <;> try contradiction
      cases ok
      exact True.intro
    · contradiction
  case barrier =>
    split at ok <;> try contradiction
    have accepted := (checked.mp ok).2
    unfold fresh at accepted
    split at accepted <;> try contradiction
    dsimp only at accepted
    split at accepted <;> try contradiction
    cases accepted
    -- A page can be empty. Either way the next phase cannot be a roll.
    split <;> exact True.intro
  case reading =>
    split at ok <;> try contradiction
    simp only [checked, pure, Except.pure, Except.ok.injEq] at ok
    obtain ⟨_, rfl⟩ := ok
    split <;> exact True.intro
  all_goals
    simp only [checked, save, pure, Except.pure, Except.ok.injEq] at ok
    first | obtain ⟨_, _, rfl⟩ := ok | obtain ⟨_, rfl⟩ := ok
    exact True.intro

-- The accumulator includes every earlier row. When a report arrives,
-- the fence must already be in that prefix. Later crashes can discard
-- the report and force recovery to collect a new one.
private theorem sources {past : List Row} (prior : Supported past s) (ok : replay s rows = .ok t) :
    Supported (past ++ rows) t := by
  induction rows generalizing past s with
  | nil =>
    change Except.ok s = Except.ok t at ok
    cases ok
    simpa using prior
  | cons head tail ih =>
    simp only [replay, List.foldlM_cons] at ok
    cases first : step s head.kind head.args with
    | error reason =>
      rw [first] at ok
      contradiction
    | ok after =>
      rw [first] at ok
      simpa using ih (next prior first) ok

/-- Cut a recording just before a seal. A successful seal has a current
report from an assigned disk. Its length covers every saved record in
this segment, including a record whose client reply was lost. -/
theorem seal_source {log : Nat} (before : replay { log, active := a } rows = .ok s)
    (closing : s.phase = .moving m) (accepted : step s "seal" [op, segment, count] = .ok t) :
    op = m.operation ∧ segment = s.active.number ∧ count = s.records.length - s.active.start ∧
    (∃ id ∈ s.active.copies, CurrentReport rows op segment id count) ∧
    ∀ offset, s.active.start ≤ offset → offset < s.records.length → Sealed (offset - s.active.start) count := by
  have prior := sources (past := []) (s := { log, active := a }) True.intro before
  simp only [Supported, closing, List.nil_append] at prior
  simp only [step, closing, move] at accepted
  split at accepted <;> simp [checked, pure, Except.pure] at accepted
  obtain ⟨⟨⟨⟨⟨present, _⟩, rfl⟩, rfl⟩, rfl⟩, _⟩ := accepted

  -- Pick any report still in the inbox. Its fence identifies a member
  -- of this assignment. Convert the absolute offset to a local index.
  obtain ⟨id, member⟩ := List.exists_mem_of_ne_nil _ present
  obtain ⟨frozen, current⟩ := prior.inbox id member
  refine ⟨rfl, rfl, rfl, ⟨id, (prior.disk id frozen).1, current⟩, ?_⟩
  intro offset live saved
  unfold Sealed
  omega

end QuorumKit.HistoryChecks.AppendTrace
