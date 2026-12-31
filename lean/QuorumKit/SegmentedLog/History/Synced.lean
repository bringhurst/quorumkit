import QuorumKit.SegmentedLog.History.Callbacks

/-!
# Can the archive lose a synced correction before it applies?

Start at the worker saving an append. Follow its sync and any later
inputs until the worker is idle. Recover the partition execution from
the actual run. Its first event must apply the saved command or restart
from the same disk. Both paths reach the same journal. Use the caller
contract there for the rest of the execution.
-/

namespace QuorumKit.SegmentedLog.Callbacks
open Snapshot Host

variable {origin : Nat} {w pending last : Worker} {inputs : List Input}

/-- The host checks a packet against the group decision at delivery.
The premise concerns only packets at reachable cuts. A disk callback
carries no decision and an ignored notification needs no witness. -/
def Authorized (origin : Nat) (w : Worker) (inputs : List Input) : Prop :=
  ∀ (earlier : List Input) cmd later current, inputs = earlier ++ Input.packet cmd :: later →
    earlier.foldlM (Worker.step origin) w = some current → Trusted current (.packet cmd)

/-- Extract the model events from a successful worker run. In the
induction step the tail starts one input later, so prepend that input
to every prefix at which the host has to check a decision. -/
theorem dispatch (packets : Authorized origin w inputs)
    (run : inputs.foldlM (Worker.step origin) w = some last) :
    ∃ events, Dispatch origin w inputs last events := by
  induction inputs generalizing w with
  | nil =>
    simp at run
    subst last
    exact ⟨_, .done⟩
  | cons input rest ih =>
    simp [List.foldlM_cons, Option.bind_eq_some_iff] at run
    obtain ⟨next, step, tail⟩ := run
    have trusted : Trusted w input := by
      cases input with
      | packet cmd => exact packets [] cmd rest w rfl rfl
      | _ => trivial

    have later : Authorized origin next rest := by
      intro earlier cmd suffix current cut reached
      apply packets (input :: earlier) cmd suffix current (by simp [cut])
      simp [List.foldlM_cons, step, reached]
    obtain ⟨_, dispatched⟩ := ih later tail
    exact ⟨_, .step trusted step dispatched⟩

/-- No visible step can pass a pending application. Restart reads the
same slot the application would have used. Old callbacks have already
been removed by the projection. -/
private theorem resume {disk : Store} {before after : State} {cmd : Command}
    {events : List Event} {final : Replica} (stored : Stored origin disk after)
    (chosen : Chosen before cmd after)
    (run : Execution origin ⟨disk, before, .awaitingApply cmd⟩ events final)
    (idle : final.phase = .idle) :
    ∃ rest, Execution origin ⟨disk, after, .idle⟩ rest final := by
  cases run with
  | done => contradiction
  | @step _ _ _ event _ _ accept tail =>
    cases event <;> simp [Replica.step, chosen.exec, stored.booted] at accept
    all_goals
      cases accept
      exact ⟨_, tail⟩

/-- A successful sync suffices. Even if the worker has yet to apply
this command, every later idle cut has the original saved result. The
read guarantee applies until expiration. -/
theorem Worker.after_sync {segment : Segment} {writer : Writer segment Batch.Record}
    {index : Nat} {item : Batch.Record} {book : Journal Batch.Bytes}
    (prior : Stored origin w.disk w.state) (active : w.state.fenced = false)
    (commit : w.state.book.commit writer index = some (book, item))
    (saving : w.job = .save ⟨w.state.applied + 1, .append segment index item⟩)
    (sync : w.step origin (.callback w.ticket .synced) = some pending)
    (packets : Authorized origin pending inputs)
    (run : inputs.foldlM (Worker.step origin) pending = some last) (idle : last.job = .idle) :
    Specification.AppendGuarantee (History.result item) item.value (History.view book)
      (History.view last.state.book) := by
  have chosen := Chosen.append active commit
  have stored := prior.append chosen
  simp [Worker.step, Worker.finish, saving] at sync
  subst pending

  obtain ⟨_, workerRun⟩ := dispatch packets run
  obtain ⟨final, related, model⟩ := workerRun.project (.apply (cmd := ⟨w.state.applied + 1,
    .append segment index item⟩) (by simp))
  have ready : final.phase = .idle := by
    cases related <;> first | rfl | contradiction
  obtain ⟨_, tail⟩ := resume stored chosen model ready

  rw [related.state]
  exact tail.guarantee stored commit

/-- At the end of the input prefix, the pending write still carries the
choice checked on delivery. The projection also recovers the disk
witness after earlier restarts. -/
private theorem writing {r : Replica} {cmd : Command} (related : Represents w r)
    (aligned : Aligned origin r) (job : w.job = .save cmd) :
    Stored origin w.disk w.state ∧ ∃ after, Chosen w.state cmd after := by
  cases related <;> simp at job
  case save decision =>
    subst cmd
    exact ⟨aligned, decision⟩

/-- A sync callback carries only its ticket. Recover the writer, the
committed frame and the saved result from the earlier delivery. Starting
with a checked disk and checking packets suffices at every later sync. -/
theorem Dispatch.synced_append {start : Worker} {replica : Replica} {earlier : List Input}
    {events : List Event} {segment : Segment} {slot index : Nat} {item : Batch.Record}
    (head : Dispatch origin start earlier w events) (initial : Represents start replica)
    (aligned : Aligned origin replica) (job : w.job = .save ⟨slot, .append segment index item⟩)
    (sync : w.step origin (.callback w.ticket .synced) = some pending)
    (packets : Authorized origin pending inputs)
    (run : inputs.foldlM (Worker.step origin) pending = some last) (idle : last.job = .idle) :
    ∃ (writer : Writer segment Batch.Record) (book : Journal Batch.Bytes),
      w.state.book.commit writer index = some (book, item) ∧
      Specification.AppendGuarantee (History.result item) item.value (History.view book)
        (History.view last.state.book) := by
  obtain ⟨_, related, execution⟩ := head.project initial
  obtain ⟨stored, _, chosen⟩ := writing related (execution.project aligned).1 job
  -- The append constructor fixes the next partition slot and names the
  -- exact item whose cumulative acknowledgments authorized this save.
  cases chosen with
  | append active commit =>
    exact ⟨_, _, commit, Worker.after_sync stored active commit job sync packets run idle⟩

/-- A restart brings no command. Any packet in the longer trace
already had a decision witness in the original trace. -/
private theorem Authorized.restart (packets : Authorized origin w inputs) (switched : Bool) :
    Authorized origin w (inputs ++ [.restart switched]) := by
  intro earlier cmd later current split reached
  rcases List.append_eq_append_iff.mp split with ⟨extra, _, impossible⟩ | ⟨suffix, splitInputs, atPacket⟩
  · -- The single restart cannot contain the packet.
    have found : Input.packet cmd ∈ [Input.restart switched] := by
      rw [impossible]
      exact List.mem_append_right _ List.mem_cons_self
    simp at found
  · cases suffix with
    | nil => simp at atPacket
    | cons input rest =>
      have same : Input.packet cmd = input := (List.cons.inj atPacket).1
      subst input
      exact packets earlier cmd rest current splitInputs reached

/-- The application can trail the durable state by one pending command.
During a snapshot, either possible manifest leads back to the same state.
In each case a fresh worker can open the disk and start idle. -/
private theorem Represents.restart {replica : Replica} (rel : Represents last replica)
    (aligned : Aligned origin replica) (switched : Bool) :
    ∃ fresh, last.step origin (.restart switched) = some fresh ∧ fresh.job = .idle := by
  have opens {disk : Store} {state : State} (stored : Stored origin disk state) :
      reopen origin disk.committed disk.base disk.log = some state := by
    simpa [boot, Option.bind_eq_some_iff] using stored.booted
  cases rel <;> simp only [Aligned] at aligned
  case idle | save => simp [Worker.step, Worker.recover, opens aligned]
  case apply =>
    obtain ⟨_, _, stored⟩ := aligned
    simp [Worker.step, Worker.recover, opens stored]
  case checkpoint disk state ticket image install =>
    have current := aligned.1.select aligned.2 install switched
    simp [Worker.step, Worker.recover, opens current]

/-- Cut power anywhere after the sync, including during a different
save, a missing application callback or an interrupted snapshot. The
worker must be able to reopen. The retry still names the saved frame. -/
theorem Dispatch.recovered_append {start : Worker} {replica : Replica} {earlier : List Input}
    {events : List Event} {segment : Segment} {slot index : Nat} {item : Batch.Record}
    (head : Dispatch origin start earlier w events) (initial : Represents start replica)
    (aligned : Aligned origin replica) (job : w.job = .save ⟨slot, .append segment index item⟩)
    (sync : w.step origin (.callback w.ticket .synced) = some pending)
    (packets : Authorized origin pending inputs)
    (run : inputs.foldlM (Worker.step origin) pending = some last) (switched : Bool) :
    ∃ fresh, last.step origin (.restart switched) = some fresh ∧ fresh.job = .idle ∧
      ∃ (writer : Writer segment Batch.Record) (book : Journal Batch.Bytes),
        w.state.book.commit writer index = some (book, item) ∧
        Specification.AppendGuarantee (History.result item) item.value (History.view book)
          (History.view fresh.state.book) := by
  -- Carry the disk witness across the sync and the rest of the inputs.
  obtain ⟨_, saving, prefixRun⟩ := head.project initial
  obtain ⟨_, waiting, saved⟩ := saving.step (input := .callback w.ticket .synced) trivial sync
  obtain ⟨_, tail⟩ := dispatch packets run
  obtain ⟨_, related, suffix⟩ := tail.project waiting
  have durable := (saved.project (prefixRun.project aligned).1).1
  obtain ⟨fresh, opened, idle⟩ := related.restart (suffix.project durable).1 switched

  -- Reuse the idle-cut theorem only after constructing that last step.
  have extended : (inputs ++ [Input.restart switched]).foldlM (Worker.step origin) pending = some fresh := by
    simp [List.foldlM_append, run, opened]
  exact ⟨fresh, opened, idle, head.synced_append initial aligned job sync
    (packets.restart switched) extended idle⟩

end QuorumKit.SegmentedLog.Callbacks
