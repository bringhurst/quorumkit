import QuorumKit.SegmentedLog.Callbacks
import QuorumKit.SegmentedLog.History.Append

/-!
# Does the worker apply the command that reached disk?

Keep the decision witness from the packet until its sync completes.
Then relate the last disk entry to the command the partition model is
waiting to apply. Map each accepted input to one model event. Drop a
late callback only after showing it leaves the worker unchanged.
-/

namespace QuorumKit.SegmentedLog.Callbacks
open Snapshot Host

variable {origin : Nat} {worker next : Worker} {replica : Replica} {input : Input}

/-- The host authenticates the partition decision on packet delivery.
No further proof of the decision arrives with the disk callback. -/
def Trusted (w : Worker) : Input → Prop
  | .packet command => ∃ after, Chosen w.state command after
  | _ => True

/-- The application job carries no command. Its argument in the model
must be the last command in the worker's durable log. -/
inductive Represents : Worker → Replica → Prop where
  | idle {disk state ticket} : Represents ⟨disk, state, ticket, .idle⟩ ⟨disk, state, .idle⟩
  | save {disk state ticket cmd} (decision : ∃ after, Chosen state cmd after) :
      Represents ⟨disk, state, ticket, .save cmd⟩ ⟨disk, state, .writing cmd⟩
  | apply {disk : Store} {state ticket cmd} (last : disk.log.getLast? = some cmd) :
      Represents ⟨disk, state, ticket, .apply⟩ ⟨disk, state, .awaitingApply cmd⟩
  | checkpoint {disk state ticket image install} : Represents ⟨disk, state, ticket, .checkpoint image install⟩
      ⟨disk, state, .copying image install⟩

theorem Represents.state (rel : Represents worker replica) : worker.state = replica.state := by
  cases rel <;> rfl

def observe (current : Ticket) : Input → List Event
  | .packet command => [.deliver command]
  | .snapshot => [.snapshot]
  | .restart switched => [.restart switched]
  | .callback id result =>
    if id ≠ current then [] else
      match result with
      | .synced => [.saved]
      | .apply => [.apply]
      | .file operation => [.file operation]
      | .publish => [.publish]

/-- A live callback can complete only the job at the head of the queue.
The install checks also prevent early publication after a failed sync. -/
private theorem completion {result : Completion} (rel : Represents worker replica)
    (ok : worker.finish result = some next) :
    ∃ after, Represents next after ∧
      Execution origin replica (observe worker.ticket (.callback worker.ticket result)) after := by
  cases rel <;> cases result <;> simp [Worker.finish, observe, Option.bind_eq_some_iff] at ok ⊢
  case save.synced decision =>
    subst next
    -- Saving schedules application and appends exactly one command.
    exact ⟨_, .apply (by simp), .step decision rfl .done⟩
  case apply.apply last =>
    obtain ⟨_, found, _, applied, rfl⟩ := ok
    rw [last] at found
    cases found
    refine ⟨_, .idle, .step trivial ?_ .done⟩
    simp [Replica.step, applied]
    rfl
  case checkpoint.file =>
    obtain ⟨_, advanced, rfl⟩ := ok
    exact ⟨_, .checkpoint, .step trivial (by simp [Replica.step, advanced]) .done⟩
  case checkpoint.publish =>
    split at ok <;> try contradiction
    rename_i durable
    simp [guard, Option.bind_eq_some_iff] at ok
    obtain ⟨success, rfl⟩ := ok
    refine ⟨_, .idle, .step trivial ?_ .done⟩
    simp [Replica.step, durable, success, guard]
    rfl

/-- Project a single accepted input. Restart reads the durable slot and
manifest even if a callback from the previous open is still in flight. -/
theorem Represents.step (rel : Represents worker replica) (trusted : Trusted worker input)
    (ok : worker.step origin input = some next) :
    ∃ after, Represents next after ∧ Execution origin replica (observe worker.ticket input) after := by
  cases input with
  | packet command =>
    cases rel <;> simp [Worker.step, guard, Option.bind_eq_some_iff] at ok
    obtain ⟨slot, rfl⟩ := ok
    exact ⟨_, .save trusted, .step trivial (by simp [Replica.step, slot, guard]) .done⟩
  | snapshot =>
    cases rel <;> simp [Worker.step, guard, Option.bind_eq_some_iff] at ok
    obtain ⟨_, captured, rfl⟩ := ok
    exact ⟨_, .checkpoint, .step trivial (by simp [Replica.step, captured]) .done⟩
  | callback id result =>
    by_cases same : id = worker.ticket
    · subst id
      exact completion rel (by simpa [Worker.step] using ok)
    · -- A delayed notification cannot change the current job or disk.
      simp [Worker.step, same] at ok
      subst next
      exact ⟨_, rel, by simp [observe, same, Execution.done]⟩
  | restart switched =>
    cases rel <;> simp [Worker.step, Worker.recover, Option.bind_eq_some_iff] at ok
    all_goals
      obtain ⟨_, opened, rfl⟩ := ok
      exact ⟨_, .idle, .step trivial (by simp [Replica.step, boot, opened]) .done⟩

/-- The host sees packets and tagged callbacks. The last column keeps
only the partition events, in delivery order. -/
inductive Dispatch (origin : Nat) : Worker → List Input → Worker → List Event → Prop where
  | done {w} : Dispatch origin w [] w []
  | step {w t last input inputs events} (packet : Trusted w input)
      (accept : w.step origin input = some t) (rest : Dispatch origin t inputs last events) :
      Dispatch origin w (input :: inputs) last (observe w.ticket input ++ events)

variable {inputs : List Input} {events : List Event}

theorem Dispatch.replay (run : Dispatch origin worker inputs next events) :
    inputs.foldlM (Worker.step origin) worker = some next := by
  induction run with
  | done => rfl
  | step _ accept _ ih => simp [List.foldlM_cons, accept, ih]

private theorem append {a b c : Replica} {first rest : List Event}
    (head : Execution origin a first b) (tail : Execution origin b rest c) :
    Execution origin a (first ++ rest) c := by
  induction head with
  | done => exact tail
  | step authorized accept _ ih => exact .step authorized accept (ih tail)

/-- Induct over worker inputs. Carry the representation across each
cut, including a cut between sync and application. This recovers the
partition's certification premise from the earlier packet. -/
theorem Dispatch.project (run : Dispatch origin worker inputs next events)
    (initial : Represents worker replica) :
    ∃ after, Represents next after ∧ Execution origin replica events after := by
  induction run generalizing replica with
  | done => exact ⟨_, initial, .done⟩
  | step trusted accept _ ih =>
    obtain ⟨_, related, first⟩ := initial.step trusted accept
    obtain ⟨_, final, rest⟩ := ih related
    exact ⟨_, final, append first rest⟩

/-- A late callback after a restart cannot change the saved position or
the bytes in a read. The witness for the original commit still comes
from the partition writer and its authenticated acknowledgments. -/
theorem Dispatch.guarantee {before : Journal Batch.Bytes} {segment : Segment}
    {writer : Writer segment Batch.Record} {index : Nat} {item : Batch.Record}
    (run : Dispatch origin worker inputs next events) (initial : Represents worker replica)
    (aligned : Aligned origin replica) (save : before.commit writer index = some (worker.state.book, item)) :
    Specification.AppendGuarantee (History.result item) item.value (History.view worker.state.book)
      (History.view next.state.book) := by
  obtain ⟨_, final, execution⟩ := run.project initial
  rw [initial.state] at save
  rw [initial.state, final.state]
  exact execution.guarantee aligned save

end QuorumKit.SegmentedLog.Callbacks
