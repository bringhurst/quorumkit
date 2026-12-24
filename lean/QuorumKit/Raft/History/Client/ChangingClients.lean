import QuorumKit.Raft.History.Read.ChangingObservations
import QuorumKit.Raft.History.Client.SequentialHistory

/-!
# Client calls across voter changes

Keep log indexes in the client replay. Data entries become writes.
Barriers and voter changes advance the index without changing the value.
-/

namespace QuorumKit.Raft.History.Changing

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
  -- Locate the read inside its call interval. The floor rules out placing it before a write
  -- the caller already saw complete.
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

/-- A scheduled write has one original proposal, including when the
caller did not get a reply. The term and offset identify that proposal. -/
theorem Reached.scheduled_write_origin {rules : Rules} {last : Run} (reached : Reached rules last)
    {reads : List (ReadObservation α)} {index command : Nat}
    (scheduled : Scheduled.write index command ∈ scheduleFrom reads 0 (last.clientLog rules)) :
    ∃ write ∈ last.cluster.proposals, write.prior.length + 1 = index ∧ write.entry.command = command ∧
      (committedEntries last.cluster.commits)[write.prior.length]? = some write.entry ∧
      ∀ other ∈ last.cluster.proposals, other.prior.length + 1 = index → other.entry.term = write.entry.term → other = write := by
  obtain ⟨offset, _, projected, data, atIndex⟩ := Client.write_mem_scheduleFrom.mp scheduled
  rw [Run.clientLog, List.getElem?_map] at projected
  cases original : (committedEntries last.cluster.commits)[offset]? with
  | none => simp [original] at projected
  | some entry =>
    simp only [original, Option.map_some] at projected
    cases (Option.some.inj projected).symm
    have commandEq : entry.command = command := by
      cases tag : rules.decode entry.command <;> simp [Rules.clientEntry, tag] at data
      exact data
    rcases committedEntries_source last.cluster.commits with empty | ⟨record, logged, same⟩
    · simp [empty] at original
    · obtain ⟨write, wrote, position, proposal⟩ := reached.commit_entry_origin logged (same ▸ original)
      refine ⟨write, wrote, by omega, proposal ▸ commandEq, ?_, ?_⟩
      · simpa [position, proposal] using original
      · intro other submitted slot term
        have sameSlot : other.prior.length = write.prior.length := by omega
        exact reached.safe_history.unique_writes other submitted write wrote term sameSlot

/-- A new caller's data entry follows the entire commit at invocation.
This applies when a reply is lost after the proposal commits. -/
theorem Continues.write_index_after_invocation {rules : Rules} {invoked last : Run}
    (path : Continues rules invoked last) (reached : Reached rules invoked)
    {write : Proposal} (fresh : write ∉ invoked.cluster.proposals) (submitted : write ∈ last.cluster.proposals)
    {record : CommitRecord} (recorded : record ∈ last.cluster.commits)
    (found : record.entries[write.prior.length]? = some write.entry) :
    (committedEntries invoked.cluster.commits).length < write.prior.length + 1 := by
  rcases committedEntries_source invoked.cluster.commits with empty | ⟨prior, earlier, same⟩
  · simp [empty]
  · rw [same]
    exact Nat.lt_succ_of_le (path.new_proposal_after_invocation reached fresh submitted recorded found earlier)

/-- A committed write goes into the final schedule after the prefix at
invocation. Its slot is covered at the point where it was reported committed. -/
theorem Continues.committed_write_in_schedule {rules : Rules} {invoked observed last : Run}
    (atCall : Reached rules invoked) (toCommit : Continues rules invoked observed)
    (afterCommit : Continues rules observed last) {write : Proposal}
    (fresh : write ∉ invoked.cluster.proposals) (submitted : write ∈ observed.cluster.proposals)
    {record : CommitRecord} (logged : record ∈ observed.cluster.commits)
    (found : record.entries[write.prior.length]? = some write.entry)
    (data : rules.decode write.entry.command = .data) (reads : List (ReadObservation α)) :
    let index := write.prior.length + 1
    Scheduled.write index write.entry.command ∈ scheduleFrom reads 0 (last.clientLog rules) ∧
      (committedEntries invoked.cluster.commits).length < index ∧
      index ≤ (committedEntries observed.cluster.commits).length := by
  have atCommit := toCommit.reached atCall
  refine ⟨(afterCommit.reached atCommit).data_scheduled reads (afterCommit.keeps_commits logged) found data,
    toCommit.write_index_after_invocation atCall fresh submitted logged found, ?_⟩
  have present := (List.getElem?_eq_some_iff.mp found).1
  exact Nat.le_trans (Nat.succ_le_of_lt present) (atCommit.commit_prefix_of_entries logged).length_le

/-- A successful callback names a data entry applied at the submitting
replica. Pairing the caller slot with the proposal remains a host rule. -/
theorem AppliedRun.Reached.completed_write_in_schedule {rules : Rules} {invoked last : Run} {app : AppliedRun}
    (atCall : Changing.Reached rules invoked) (atReply : Reached rules app)
    (toReply : Continues rules invoked app.run) (afterReply : Continues rules app.run last)
    {write : Proposal} (fresh : write ∉ invoked.cluster.proposals) (submitted : write ∈ app.run.cluster.proposals)
    (applied : write.prior.length < app.applied write.leader)
    (committed : write.prior.length < (app.run.cluster.nodes write.leader).committed)
    {entry : Entry} (stored : (app.run.cluster.nodes write.leader).entries[write.prior.length]? = some entry)
    (term : entry.term = write.entry.term) (data : rules.decode write.entry.command = .data)
    (reads : List (ReadObservation α)) :
    let index := write.prior.length + 1
    Scheduled.write index write.entry.command ∈ scheduleFrom reads 0 (last.clientLog rules) ∧
      (committedEntries invoked.cluster.commits).length < index ∧
      index ≤ (committedEntries app.run.cluster.commits).length := by
  obtain ⟨record, logged, found⟩ := atReply.completed_proposal submitted applied committed stored term
  exact toReply.committed_write_in_schedule atCall afterReply fresh submitted logged found data reads

/-- A read point covers the commits at invocation and lies before the reply. -/
theorem ReadPoint.covers_invocation {rules : Rules} {invoked point response : Run} {index : Nat}
    (within : ReadPoint rules invoked point response index) (reached : Reached rules invoked) :
    (committedEntries invoked.cluster.commits).length ≤ index := by
  rcases within with ⟨_, same⟩ | ⟨_, crossing⟩
  · exact Nat.le_of_eq same.symm
  · exact Nat.le_of_lt (Nat.lt_of_le_of_lt (crossing.incoming.committed_entries_grow reached).length_le crossing.pending)

/-- The first reply precedes the second invocation. The second call
uses the commit at invocation or a later prefix. A write needs a new
slot. Reads of the same slot use the host's invocation order. -/
theorem client_schedule_real_time {rules : Rules} {replied invoked last : Run}
    (reached : Reached rules replied) (before : Continues rules replied invoked)
    (reads : List (ReadObservation α)) {left right : Nat} :
    let schedule := scheduleFrom reads 0 (last.clientLog rules)
    ∀ (i : left < schedule.length) (j : right < schedule.length),
    schedule[left].index ≤ (committedEntries replied.cluster.commits).length →
    (match schedule[right] with
      | .write index _ => (committedEntries invoked.cluster.commits).length < index
      | .read read => (committedEntries invoked.cluster.commits).length ≤ read.index ∧
          ∀ earlier, schedule[left] = .read earlier → earlier.id < read.id) → left < right := by
  dsimp only
  intro i j published later

  -- Replay the committed commands with each read at the index it observed. Now we can
  -- compare positions in a single list.
  let schedule := scheduleFrom reads 0 (last.clientLog rules)
  let a := schedule[left]
  let b := schedule[right]
  have grows := (before.committed_entries_grow reached).length_le
  have fits : a.index ≤ (committedEntries invoked.cluster.commits).length := Nat.le_trans published grows
  by_cases inOrder : left < right
  · exact inOrder
  apply False.elim
  have noOrder : ¬ (b.index < a.index ∨ b.index = a.index ∧ b.sameIndexOrder a) := by
    cases next : b with
    | write index command =>
      rw [show (scheduleFrom reads 0 (last.clientLog rules))[right] = b from rfl, next] at later
      have higher := Nat.lt_of_le_of_lt fits later
      rintro (older | ⟨equal, _⟩)
      · exact Nat.not_lt_of_ge (Nat.le_of_lt higher) older
      · exact Nat.ne_of_gt higher equal
    | read read =>
      rw [show (scheduleFrom reads 0 (last.clientLog rules))[right] = b from rfl, next] at later
      rintro (older | ⟨_, tied⟩)
      · have strictly : read.index < a.index := older
        omega
      · cases first : a with
        | write index command => simp [first, Scheduled.sameIndexOrder] at tied
        | read earlier =>
          have ids : earlier.id < read.id := later.2 earlier first
          have reversed : read.id ≤ earlier.id := by simpa [next, first, Scheduled.sameIndexOrder] using tied
          omega
  rcases Nat.eq_or_lt_of_le (Nat.le_of_not_gt inOrder) with same | reversed
  · subst right
    cases first : a with
    | write index command =>
      rw [show (scheduleFrom reads 0 (last.clientLog rules))[left] = a from rfl, first] at later
      have indexEq : a.index = index := by simp [first, Scheduled.index]
      omega
    | read read =>
      rw [show (scheduleFrom reads 0 (last.clientLog rules))[left] = a from rfl, first] at later
      exact Nat.lt_irrefl read.id (later.2 read rfl)
  · exact noOrder ((Client.schedule_ordered_with_ties reads 0 (last.clientLog rules)).rel_getElem_of_lt j i reversed)

end QuorumKit.Raft.History.Changing
