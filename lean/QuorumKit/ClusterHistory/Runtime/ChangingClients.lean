import QuorumKit.ClusterHistory.Runtime.ChangingObservations
import QuorumKit.ClusterHistory.SequentialHistory

/-!
# Client calls across voter changes

Keep log indexes in the client replay. Data entries become writes.
Barriers and voter changes advance the index without changing the value.
-/

namespace QuorumKit.ClusterHistory.Changing

open Client (Machine ReadObservation Scheduled scheduleFrom)

def Rules.clientEntry (rules : Rules) (entry : Entry) : Entry :=
  { entry with command := match rules.decode entry.command with
    | .data => entry.command + 1
    | _ => 0 }

def Run.clientLog (run : Run) (rules : Rules) : List Entry :=
  (committedEntries run.cluster.commits).map rules.clientEntry

def Rules.applyClient (rules : Rules) (machine : Machine α) (state : α) (entry : Entry) : α :=
  machine.apply state (rules.clientEntry entry)

/-- A read value comes from an applied prefix at a point in the caller's
interval. The path from the response keeps that prefix in the final log. -/
def ReadInHistory (rules : Rules) (machine : Machine α) (last : Run) (read : ReadObservation α) : Prop :=
  ∃ invoked point response, Reached rules invoked ∧ Continues rules invoked response ∧
    ReadPoint rules invoked point response read.index ∧ Continues rules response last ∧
    0 < read.index ∧ read.value =
      ((committedEntries point.cluster.commits).take read.index).foldl (rules.applyClient machine) machine.initial

/-- Put a sampled value in the history after the read floor and ordered
apply have placed it in the caller's interval. -/
theorem ReadInHistory.of_applied {rules : Rules} {machine : Machine α} {invoked : Run} {response : AppliedRun}
    (atInvocation : Reached rules invoked) (atResponse : AppliedRun.Reached rules response)
    (interval : Continues rules invoked response.run) {last : Run} (later : Continues rules response.run last)
    (peer : Peer) {read : ReadObservation α} (index : read.index = response.applied peer) (positive : 0 < read.index)
    (covers : (committedEntries invoked.cluster.commits).length ≤ read.index)
    (known : read.index ≤ (response.run.cluster.nodes peer).committed)
    (sampled : read.value =
      ((response.run.cluster.nodes peer).entries.take read.index).foldl (rules.applyClient machine) machine.initial) :
    ReadInHistory rules machine last read := by
  obtain ⟨point, within, value⟩ := atResponse.read_point_after_floor atInvocation interval peer
    (index ▸ covers) (index ▸ known) machine.initial (rules.applyClient machine)
  rw [← index] at within value
  exact ⟨invoked, point, response.run, atInvocation, interval, within, later, positive, sampled.trans value⟩

theorem ReadInHistory.agrees {rules : Rules} {machine : Machine α} {last : Run} {read : ReadObservation α}
    (observed : ReadInHistory rules machine last read) :
    0 < read.index ∧ read.index ≤ (last.clientLog rules).length ∧
    read.value = ((last.clientLog rules).take read.index).foldl machine.apply machine.initial := by
  obtain ⟨invoked, point, response, atInvocation, toReply, interval, afterReply, positive, value⟩ := observed
  have ⟨atPoint, throughReply, ready⟩ : Reached rules point ∧ Continues rules point response ∧
      read.index ≤ (committedEntries point.cluster.commits).length := by
    rcases interval with ⟨rfl, same⟩ | ⟨_, crossing⟩
    · exact ⟨atInvocation, toReply, Nat.le_of_eq same⟩
    · obtain ⟨event, taken⟩ := crossing.taken
      exact ⟨.next (crossing.incoming.reached atInvocation) event taken, crossing.outgoing, crossing.covered⟩
  have grows := (throughReply.trans afterReply).committed_entries_grow atPoint
  have same : (committedEntries last.cluster.commits).take read.index =
      (committedEntries point.cluster.commits).take read.index := by
    obtain ⟨_, extended⟩ := grows
    rw [← extended, List.take_append_of_le_length ready]
  refine ⟨positive, by simpa [Run.clientLog] using Nat.le_trans ready grows.length_le, ?_⟩
  rw [Run.clientLog, ← List.map_take, same, List.foldl_map]
  exact value

/-- One deterministic replay gives every recorded read the same value.
The schedule includes committed writes whose callers got no reply. -/
theorem execute_client_schedule {rules : Rules} {machine : Machine α} {last : Run}
    (reads : List (ReadObservation α))
    (observed : ∀ read ∈ reads, ReadInHistory rules machine last read) :
    let schedule := scheduleFrom reads 0 (last.clientLog rules)
    machine.executeAll machine.initial (schedule.map Scheduled.call) =
      ((last.clientLog rules).foldl machine.apply machine.initial, schedule.map Scheduled.answer) := by
  apply Client.execute_schedule_from
  intro read member _ _
  simpa using (observed read member).agrees.2.2

theorem ReadInHistory.scheduled {rules : Rules} {machine : Machine α} {last : Run}
    {reads : List (ReadObservation α)} {read : ReadObservation α} (member : read ∈ reads)
    (observed : ReadInHistory rules machine last read) :
    Scheduled.read read ∈ scheduleFrom reads 0 (last.clientLog rules) := by
  have ⟨positive, covered, _⟩ := observed.agrees
  exact Client.read_mem_scheduleFrom.mpr ⟨member, positive, by simpa using covered⟩

theorem Reached.data_scheduled {rules : Rules} {last : Run} (reached : Reached rules last)
    (reads : List (ReadObservation α)) {record : CommitRecord} (recorded : record ∈ last.cluster.commits)
    {slot : Nat} {entry : Entry} (found : record.entries[slot]? = some entry) (data : rules.decode entry.command = .data) :
    Scheduled.write (slot + 1) entry.command ∈ scheduleFrom reads 0 (last.clientLog rules) := by
  have point := (List.getElem?_eq_some_iff.mp found).choose
  obtain ⟨_, log⟩ := reached.commit_prefix_of_entries recorded
  have command : (committedEntries last.cluster.commits)[slot]? = some entry := by
    rw [← log, List.getElem?_append_left point]
    exact found
  apply Client.write_mem_scheduleFrom.mpr
  refine ⟨slot, rules.clientEntry entry, ?_, ?_, by simp⟩
  · simp [Run.clientLog, command]
  · simp [Rules.clientEntry, data]

end QuorumKit.ClusterHistory.Changing
