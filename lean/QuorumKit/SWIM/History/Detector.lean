import QuorumKit.SWIM.Detector
import QuorumKit.SWIM.History.Gossip
import QuorumKit.SWIM.History.Reports

/-!
# Does asking two helpers spend two tries?

A sends to B and D in one step. If the report about C has one try
left, only B can get it. Follow the packets in send order and each
remote row in event order. A lost packet still counts as a send.
-/

namespace QuorumKit.SWIM.History
open Detector

/-- A session follows one observer. Record all its outgoing reports
before the host chooses which packets to deliver. -/
inductive Session (start : Detector) : Detector → List Report → Prop where
  | begin : Session start start []
  | step {d sent now event out} (prior : Session start d sent)
      (accepted : d.step now event = some out) :
      Session start out.next (sent ++ out.send.flatMap Datagram.reports)

variable {start d : Detector} {sent : List Report}

private theorem Seen.update {first row : View} (prior : Seen first row)
    (input : Input) (now : Nat) :
    Seen first (input.update now row) := by
  have merge (rs : List Report) : Seen first (rs.foldl (fun v r => v.merge now r) row) := by
    induction rs generalizing row with
    | nil => exact prior
    | cons r rest ih => exact ih (prior.gossip now r)

  unfold Input.update
  cases input.probe.result <;> cases input.alarm
  · exact merge _
  · exact (merge _).timer _ _
  · exact (merge _).probe _ _
  · exact ((merge _).probe _ _).timer _ _

/-- A session never adds, removes or reorders rows. Each position
follows the single-row history, including its freshness guarantees. -/
theorem Session.rows (run : Session start d sent) :
    ∃ f : View → View, d.rows = start.rows.map f ∧ ∀ row, Seen row (f row) := by
  induction run with
  | begin => exact ⟨id, by simp, fun _ => .first⟩
  | @step _ _ now _ _ prior accepted ih =>
    obtain ⟨input, _, rfl⟩ := Option.map_eq_some_iff.mp accepted
    obtain ⟨f, rows, seen⟩ := ih
    refine ⟨input.update now ∘ f, ?_, fun row => (seen row).update input now⟩

    -- The first list holds every updated row. Compose this event's
    -- update with the one that led from the start to the previous row.
    simp only [finish, Input.refresh, rows, List.map_map]

private theorem watch_observer {observer now grace : Nat} (reports : List Report) {rows : List View}
    (opened : reports.mapM (View.watch observer now grace) = some rows) :
    ∀ row ∈ rows, row.observer = observer := by
  induction reports generalizing rows with
  | nil =>
    cases opened
    simp
  | cons report rest ih =>
    simp [List.mapM_cons, View.watch, guard, Option.bind_eq_some_iff] at opened
    obtain ⟨_, ⟨_, rfl⟩, tail, checked, rfl⟩ := opened
    exact List.forall_mem_cons.mpr ⟨rfl, ih checked⟩

/-- A suspicion timer carries the observer ID. Even when a new observer
starts with the same report at the same tick, the old alarm cannot change
any of its rows. The host must allocate a fresh node ID on restart. -/
theorem Session.old_alarm {settings : Settings} {node boot first now : Nat} {reports : List Report}
    (opened : Detector.start settings node boot first reports = some start)
    (run : Session start d sent) {token : Alarm} (old : token.observer ≠ node)
    {row : View} (member : row ∈ d.rows) : row.expire now token = row := by
  -- Find the row that discovery installed at this position. All later
  -- reports and probe results preserve its observer.
  obtain ⟨f, rows, history⟩ := run.rows
  rw [rows] at member
  obtain ⟨initial, present, rfl⟩ := List.mem_map.mp member
  have observer := (history initial).advances.1
  simp [Detector.start, guard, Option.bind_eq_some_iff] at opened
  obtain ⟨_, _, original, checked, rfl⟩ := opened
  have same := watch_observer reports checked initial present
  by_cases changed : (f initial).expire now token = f initial
  · exact changed
  · have alarm := (expires.mp changed).2.1
    exact False.elim (old ((congrArg Alarm.observer alarm).trans (observer.symm.trans same)))

private theorem pending_answer {p : Peer} {now : Nat} {id : Probe} {via : Option Node}
    {a : Attempt} (active : (p.answer now id via).next.pending = some a) :
    p.pending = some a := by
  unfold Peer.answer at active
  repeat' split at active
  all_goals first | exact active | contradiction

private theorem pending_receive {p : Peer} {now sender : Nat} {message : Message}
    {a : Attempt} (active : (p.receive now sender message).next.pending = some a) :
    p.pending = some a := by
  cases message <;> simp only [Peer.receive] at active
  repeat' split at active
  all_goals first | exact active | exact pending_answer active

/-- Find the sample behind an active probe. The witness is the observer
just before it sent the direct ping. Later events can change the row
and the probe phase. They keep the incarnation from that first step. -/
theorem Session.sample (run : Session start d sent) (idle : start.peer.pending = none)
    {a : Attempt} (active : d.peer.pending = some a) :
    ∃ before earlier row out, Session start before earlier ∧
      before.target a.probe.subject = some row ∧ row.report.incarnation = d.sampled ∧
      before.step a.started (.probe a.probe.subject a.helpers) = some out ∧
      out.next.peer.pending = some { a with phase := .direct } := by
  induction run generalizing a with
  | begin => simp [idle] at active
  | @step before earlier now event out prior accepted ih =>
    have started := accepted
    obtain ⟨input, prepared, rfl⟩ := Option.map_eq_some_iff.mp accepted
    change input.probe.next.pending = some a at active
    cases event <;> simp [Detector.prepare, guard, Option.bind_eq_some_iff] at prepared
    · obtain ⟨_, row, eligible, _, step, sent, rfl⟩ := prepared
      simp [Peer.probe, guard, Option.bind_eq_some_iff] at sent
      obtain ⟨_, _, rfl⟩ := sent
      cases Option.some.inj active
      exact ⟨before, earlier, row, _, prior, eligible, rfl, started, rfl⟩
    · obtain ⟨_, _, rfl⟩ := prepared
      exact ih (pending_receive active)
    · obtain ⟨_, rfl⟩ := prepared
      simp only [Peer.timeout] at active
      split at active
      · exact ih active
      · rename_i old pending
        split at active
        · exact ih active
        · split at active
          · contradiction
          · -- A's request to a helper changes only the phase.
            cases Option.some.inj active
            exact ih (a := old) pending
    · obtain ⟨_, rfl⟩ := prepared
      exact ih active
    · obtain ⟨_, _, rfl⟩ := prepared
      exact ih active

/-- A new incarnation can arrive between probe start and timeout.
Even if the timer reports a miss, the new row survives unchanged. -/
theorem missed_earlier {row : View} {now : Nat} {timer : Timer} {out : Result}
    (present : row ∈ d.rows) (later : d.sampled < row.report.incarnation)
    (accepted : d.step now (.timeout timer) = some out) : row ∈ out.next.rows := by
  obtain ⟨input, prepared, rfl⟩ := Option.map_eq_some_iff.mp accepted
  simp [Detector.prepare, guard, Option.bind_eq_some_iff] at prepared
  obtain ⟨_, rfl⟩ := prepared
  apply List.mem_map.mpr
  refine ⟨row, present, ?_⟩
  cases result : (d.peer.timeout now timer).result <;>
    simp [Input.update, result, View.observe, Nat.ne_of_lt later]

/-- Sending gossip preserves every probe message and destination in
order. No packet can exceed the space the host allowed for reports. -/
theorem packed (room : Nat) (g : Gossip) (packets : List Packet) :
    (pack room g packets).2.map Datagram.packet = packets ∧
    ∀ data ∈ (pack room g packets).2, data.reports.length ≤ room := by
  induction packets generalizing g with
  | nil => simp [pack]
  | cons p rest ih =>
    obtain ⟨same, fits⟩ := ih (g.attach room p).1
    simp only [pack, List.map_cons, same, List.mem_cons]
    refine ⟨rfl, ?_⟩
    intro data mem
    rcases mem with rfl | later
    · simpa [Gossip.attach] using Nat.min_le_left room g.pending.length
    · exact fits data later

private theorem Spread.recordRows {g : Gossip} {copies : Nat} (prior : Spread copies g sent)
    (rows : List View) : Spread copies (rows.foldl (fun x v => x.record v.report) g) sent := by
  induction rows generalizing g with
  | nil => exact prior
  | cons row rest ih => exact ih (prior.record row.report)

private theorem Spread.pack_all {g : Gossip} {copies : Nat} (prior : Spread copies g sent)
    (room : Nat) (packets : List Packet) :
    Spread copies (pack room g packets).1
      (sent ++ (pack room g packets).2.flatMap Datagram.reports) := by
  induction packets generalizing g sent with
  | nil => simpa [pack] using prior
  | cons p rest ih =>
    simpa only [pack, List.flatMap_cons, List.append_assoc] using ih (prior.send room p)

private theorem Spread.finish_step {copies : Nat} (prior : Spread copies d.gossip sent)
    (input : Input) (now : Nat) :
    Spread copies (d.finish now input).next.gossip
      (sent ++ (d.finish now input).send.flatMap Datagram.reports) := by
  -- Refute a rumor about the owner before selecting any reports for its ACK.
  let owner := input.reports.foldl Owner.refute d.owner
  have localNews : Spread copies
      (if owner = d.owner then d.gossip else d.gossip.record owner.report) sent := by
    split
    · exact prior
    · exact prior.record _

  let ready := localNews.recordRows (d.finish now input).changed
  exact ready.pack_all d.settings.room input.probe.send

/-- The sender starts by announcing its join. A detector session then
spends the same copy budget as the gossip rules on their own. -/
theorem Session.spread (run : Session start d sent) {settings : Settings}
    {node boot time : Nat} {others : List Report}
    (opened : Detector.start settings node boot time others = some start) :
    Spread settings.copies d.gossip sent := by
  induction run with
  | begin =>
    simp [Detector.start, guard, Option.bind_eq_some_iff] at opened
    obtain ⟨_, _, _, _, _, _, rfl⟩ := opened
    exact Spread.start.record (Owner.join node).report
  | step prior accepted ih =>
    obtain ⟨input, _, rfl⟩ := Option.map_eq_some_iff.mp accepted
    exact ih.finish_step input _

end QuorumKit.SWIM.History
