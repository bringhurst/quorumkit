import QuorumKit.Raft.History.Client.ClientOwnership

/-!
# Which writes explain a read?

Replay the committed entries through the index on the reply. Skip the
read barriers. Reading the resulting state must give the caller the
same answer as the cluster did.
-/

namespace QuorumKit.Raft.History.Client

/-- Run one call against a single machine. -/
def Machine.execute (machine : Machine α) (state : α) : Operation → α × Result α
  | .write command => (machine.write state command, .written)
  | .read => (state, .value state)

/-- Run calls in order and collect the answers in that order. -/
def Machine.executeAll (machine : Machine α) (state : α) : List Operation → α × List (Result α)
  | [] => (state, [])
  | call :: rest =>
    -- A later write can change the state. Keep the answer at this call.
    let (next, result) := machine.execute state call
    let (last, answers) := machine.executeAll next rest
    (last, result :: answers)

/-- The commands of a log prefix in their original order. -/
def writeCalls : List Entry → List Operation
  | [] => []
  | entry :: rest =>
    match entry.command with
    | 0 => writeCalls rest
    | command + 1 => .write command :: writeCalls rest

/-- Running the writes of a log prefix gives the same machine value as
applying that prefix. A no-op does not appear in the sequential calls. -/
theorem Machine.execute_writes {machine : Machine α} (entries : List Entry) (initial : α) :
    (machine.executeAll initial (writeCalls entries)).1 = entries.foldl machine.apply initial := by
  induction entries generalizing initial with
  | nil => rfl
  | cons entry rest ih =>
    cases entry with
    | mk term encoded =>
      -- Both machines skip zero. Each positive code names the preceding natural number.
      cases encoded <;> simp [writeCalls, Machine.executeAll, Machine.execute, Machine.apply, ih]

theorem Machine.execute_append_read {machine : Machine α} (calls : List Operation) (initial : α) :
    machine.executeAll initial (calls ++ [.read]) =
      let (last, answers) := machine.executeAll initial calls
      (last, answers ++ [.value last]) := by
  induction calls generalizing initial with
  | nil => rfl
  | cons call rest ih =>
    cases call <;> simp [Machine.executeAll, Machine.execute, ih]

/-- Any number of reads at one position return the same value and leave
that value in place for the next write. -/
theorem Machine.execute_reads {machine : Machine α} (count : Nat) (state : α) :
    machine.executeAll state (List.replicate count .read) = (state, List.replicate count (.value state)) := by
  induction count with
  | zero => rfl
  | succ count ih => simp [List.replicate_succ, Machine.executeAll, Machine.execute, ih]

/-- Put a read after the writes through its observed index. The
sequential machine returns the same value as the recorded reply. -/
theorem Completed.sequential_read {voters} {machine : Machine α} {last reply}
    (completed : Completed voters machine last .read reply) :
    (machine.executeAll machine.initial
      (writeCalls ((committedEntries last.app.cluster.commits).take reply.index) ++ [.read])).2.getLast? = some reply.result := by
  -- Completion ties the answer to the state at this index, even after later commits.
  have agrees := completed.2.1
  change reply.result = .value _ at agrees
  rw [Machine.execute_append_read]
  cases ran : machine.executeAll machine.initial (writeCalls ((committedEntries last.app.cluster.commits).take reply.index)) with
  | mk value answers =>
    -- Replay just the writes. The final read returns the value they left behind.
    have sameValue := Machine.execute_writes (machine := machine)
      ((committedEntries last.app.cluster.commits).take reply.index) machine.initial
    rw [ran] at sameValue
    simp [agrees]
    exact sameValue

end QuorumKit.Raft.History.Client
