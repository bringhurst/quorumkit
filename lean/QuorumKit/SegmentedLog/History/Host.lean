import QuorumKit.SegmentedLog.History.Publication
import QuorumKit.SegmentedLog.Host

/-!
# Does the callback order implement the partition log?

Keep a witness for the snapshot cut and every durable command after it.
The disk can lead the application by exactly one command. In that case
both the apply callback and recovery execute the same chosen command.
File completions, packet delivery and the disk write itself leave the
application state alone.
-/

namespace QuorumKit.SegmentedLog.Host
open Snapshot

variable {origin : Nat} {disk : Store} {state next : State} {image : Image} {cmd : Command}

/-- `prior` consists of slots still on disk that the base already covers.
The commands after it connect that base to the durable partition state. -/
structure Stored (origin : Nat) (disk : Store) (state : State) : Prop where
  marker : disk.committed = state.applied
  history : ∃ base prior entries, capture base = some disk.base ∧ base.book.first.lineage = origin ∧
    disk.log = prior ++ entries ∧ (∀ c ∈ prior, c.slot ≤ base.applied) ∧ Run base entries state

/-- The identity and slot passed to recovery come from the host, so a
successful boot must reconstruct exactly the witnessed partition state. -/
theorem Stored.booted (onDisk : Stored origin disk state) :
    boot origin disk = some ⟨disk, state, .idle⟩ := by
  obtain ⟨base, prior, entries, saved, rfl, log, past, run⟩ := onDisk.history
  simp [boot, onDisk.marker, log, run.reopened saved past]

theorem Stored.append (onDisk : Stored origin disk state) (chosen : Chosen state cmd next) :
    Stored origin { disk with log := disk.log ++ [cmd], committed := cmd.slot } next := by
  obtain ⟨base, prior, entries, saved, name, log, past, run⟩ := onDisk.history
  refine ⟨?_, base, prior, entries ++ [cmd], saved, name, ?_, past, run.append (.step chosen .done)⟩
  · cases chosen <;> rfl
  · simp [log, List.append_assoc]

/-- No new command can enter during installation. Every slot left on
this disk is already covered by the new snapshot, even after a short
truncation. An idle host can start a second snapshot from this one. -/
private theorem Stored.replaced (onDisk : Stored origin disk state) (saved : capture state = some image)
    {log : List Command} (subset : ∀ c ∈ log, c ∈ disk.log) :
    Stored origin { disk with base := image, log } state := by
  obtain ⟨base, prior, entries, _, name, decomposition, past, run⟩ := onDisk.history
  obtain ⟨le, same, covered⟩ := run.slots
  refine ⟨onDisk.marker, state, log, [], saved, same.symm.trans name, by simp, ?_, .done⟩
  intro c member
  have present := subset c member
  rw [decomposition] at present
  rcases List.mem_append.mp present with old | recent
  · exact Nat.le_trans (past c old) le
  · exact covered c recent

theorem Stored.select (onDisk : Stored origin disk state) (saved : capture state = some image)
    (install : Install) (switched : Bool) : Stored origin (disk.select image install switched) state := by
  unfold Store.select Install.crash
  cases install.stage with
  | durable through =>
    exact onDisk.replaced saved (fun _ h => List.dropWhile_subset _ h)
  | renamed =>
    cases switched
    · exact onDisk
    · exact onDisk.replaced saved (fun _ h => h)
  | _ => exact onDisk

/-- The host authenticates each durable decision. In particular `Chosen.append`
needs a writer whose cumulative ACKs cover the actual frame at this index.
The callback queue is drained before restart. Each completion belongs to
the one operation in flight on this replica. -/
def Certified (r : Replica) (event : Event) : Prop :=
  match r.phase, event with
  | .writing c, .saved => ∃ after, Chosen r.state c after
  | _, _ => True

/-- While waiting for application the disk leads by one slot. Keep the
choice witness so the command can be applied by either recovery path. -/
def Aligned (origin : Nat) (r : Replica) : Prop :=
  match r.phase with
  | .awaitingApply c => ∃ after, Chosen r.state c after ∧ Stored origin r.disk after
  | .copying target _ => Stored origin r.disk r.state ∧ capture r.state = some target
  | _ => Stored origin r.disk r.state

variable {r t : Replica} {event : Event}

/-- One host event either leaves the applied state alone or applies one
partition decision. Both cases preserve the disk witness. -/
theorem refines (before : Aligned origin r) (authorized : Certified r event)
    (step : r.step origin event = some t) :
    Aligned origin t ∧ (t.state = r.state ∨ ∃ command, Chosen r.state command t.state) := by
  obtain ⟨disk, state, phase⟩ := r
  cases phase <;> cases event <;>
    simp [Aligned, Certified, Replica.step, guard, Option.bind_eq_some_iff] at before authorized step
  case idle.deliver =>
    obtain ⟨_, rfl⟩ := step
    exact ⟨before, .inl rfl⟩
  case idle.snapshot =>
    obtain ⟨_, saved, rfl⟩ := step
    exact ⟨⟨before, saved⟩, .inl rfl⟩
  case idle.restart | writing.restart =>
    rw [before.booted] at step
    cases step
    exact ⟨before, .inl rfl⟩
  case writing.saved =>
    obtain ⟨_, chosen⟩ := authorized
    subst t
    exact ⟨⟨_, chosen, before.append chosen⟩, .inl rfl⟩
  case awaitingApply.apply =>
    obtain ⟨_, chosen, stored⟩ := before
    obtain ⟨_, applied, rfl⟩ := step
    -- The application only sees the bytes of the chosen command.
    rw [chosen.exec] at applied
    cases applied
    exact ⟨stored, .inr ⟨_, chosen⟩⟩
  case awaitingApply.restart =>
    obtain ⟨_, chosen, stored⟩ := before
    rw [stored.booted] at step
    cases step
    exact ⟨stored, .inr ⟨_, chosen⟩⟩
  case copying.file =>
    obtain ⟨_, _, rfl⟩ := step
    exact ⟨before, .inl rfl⟩
  case copying.publish image install =>
    split at step <;> try contradiction
    simp [Option.bind_eq_some_iff] at step
    obtain ⟨_, rfl⟩ := step
    exact ⟨before.1.select before.2 install true, .inl rfl⟩
  case copying.restart image install switched =>
    -- A crash in the rename window can recover either generation.
    have stored := before.1.select before.2 install switched
    rw [stored.booted] at step
    cases step
    exact ⟨stored, .inl rfl⟩

/-- Keep every accepted event, including file writes and crashes that
leave the application unchanged. The host certifies disk completions. -/
inductive Execution (origin : Nat) : Replica → List Event → Replica → Prop where
  | done {r : Replica} : Execution origin r [] r
  | step {r t last : Replica} {event : Event} {rest : List Event}
      (authorized : Certified r event) (accept : r.step origin event = some t)
      (tail : Execution origin t rest last) : Execution origin r (event :: rest) last

variable {events : List Event}

theorem Execution.replay (run : Execution origin r events t) :
    events.foldlM (Replica.step origin) r = some t := by
  induction run with
  | done => rfl
  | step _ accept _ ih => simp [List.foldlM_cons, accept, ih]

/-- Project the entire callback history to the partition group's chosen
commands. A restart between sync and application contributes one command.
A second restart contributes none. -/
theorem Execution.project (run : Execution origin r events t) (before : Aligned origin r) :
    Aligned origin t ∧ ∃ entries, Run r.state entries t.state := by
  induction run with
  | done => exact ⟨before, [], .done⟩
  | step authorized accept _ ih =>
    obtain ⟨aligned, same | applied⟩ := refines before authorized accept
    · obtain ⟨after, entries, tail⟩ := ih aligned
      exact ⟨after, entries, same ▸ tail⟩
    · obtain ⟨after, entries, tail⟩ := ih aligned
      obtain ⟨cmd, chosen⟩ := applied
      exact ⟨after, cmd :: entries, .step chosen tail⟩

end QuorumKit.SegmentedLog.Host
