import QuorumKit.SWIM.History.Detector
import QuorumKit.SWIM.Lifeguard.Buddy

/-!
# Can C refute the warning on a helper's ping?

A asks B to check C. B suspects C at incarnation 7. With one free
slot C should hear about 7 even if B used its last copy on D.
A second delivery of the same ping must leave C at 8.

See Lifeguard §IV-C for the warning and SWIM §4.2 for the reply.
-/

namespace QuorumKit.SWIM.History.Lifeguard.Buddy
open QuorumKit.SWIM.Lifeguard.Buddy

variable {d : Detector} {g : Gossip} {packet : Packet} {row : View} {id : Probe}
  {now : Nat} {out : Detector.Result}

/-- Only a ping to the suspect can earn a slot. Requests to helpers
and replies still use the ordinary gossip order. -/
theorem warned {news : Report} : warning d packet = some news ↔
    ∃ probe, packet.message = .ping probe ∧ probe.subject = packet.to ∧
      ∃ v, d.view packet.to = some v ∧ v.report.state = .suspect ∧ v.report = news := by
  cases msg : packet.message <;> simp [warning, msg, guard, Option.bind_eq_some_iff]

theorem ordinary (skip : warning d packet = none) :
    attach d g packet = g.attach d.settings.room packet := by
  cases room : d.settings.room <;> simp [attach, skip, room]

/-- Charge each queue entry on the packet, including a warning sent
after the last gossip copy. -/
theorem charged (d : Detector) (g : Gossip) (packet : Packet) :
    (attach d g packet).1.entries =
      g.entries.map (Gossip.Entry.charge (attach d g packet).2.reports) := by
  unfold attach
  split <;> rfl

private theorem fits (d : Detector) (g : Gossip) (packet : Packet) :
    (attach d g packet).2.packet = packet ∧
    (attach d g packet).2.reports.length ≤ d.settings.room := by
  unfold attach
  split
  · rename_i room news slots _
    simp [slots, Nat.min_le_left]
  · simpa [Gossip.attach] using Nat.min_le_left d.settings.room g.pending.length

private theorem packed (d : Detector) (g : Gossip) (packets : List Packet) :
    (pack d g packets).2.map Datagram.packet = packets ∧
    ∀ data ∈ (pack d g packets).2, ∃ before, data = (attach d before data.packet).2 := by
  induction packets generalizing g with
  | nil => simp [pack]
  | cons packet rest ih =>
    obtain ⟨same, later⟩ := ih (attach d g packet).1
    simp only [pack, List.map_cons, same, List.mem_cons, (fits d g packet).1, true_and]

    rintro data (rfl | next)
    · exact ⟨g, by rw [(fits d g packet).1]⟩
    · exact later data next

theorem refused (d : Detector) (now : Nat) (event : Event) :
    step d now event = none ↔ d.step now event = none := by
  cases prepared : d.prepare now event <;> simp [step, Detector.step, prepared]

/-- Set the gossip queue aside. One event has the same local result,
rows, clocks and outgoing probe messages as SWIM on the same input. -/
theorem unchanged {event : Event} (run : step d now event = some out) :
    ∃ basic, d.step now event = some basic ∧
      out.next = { basic.next with gossip := out.next.gossip } ∧
      out.result = basic.result ∧ out.changed = basic.changed ∧
      out.send.map Datagram.packet = basic.send.map Datagram.packet := by
  simp [step, Option.bind_eq_some_iff] at run
  obtain ⟨input, prepared, rfl⟩ := run

  refine ⟨d.finish now input, by simp [Detector.step, prepared], rfl, rfl, rfl, ?_⟩
  simp only [Detector.finish, (packed _ _ _).1, (History.packed _ _ _).1]

/-- The witness is the queue just before this packet. Each earlier
packet may have spent some of its gossip copies. -/
private theorem selected {event : Event} {data : Datagram} (run : step d now event = some out)
    (sent : data ∈ out.send) : ∃ before, data = (attach out.next before data.packet).2 := by
  simp [step, Option.bind_eq_some_iff] at run
  obtain ⟨input, _, rfl⟩ := run
  obtain ⟨before, same⟩ := (packed _ _ input.probe.send).2 data sent
  exact ⟨before, same⟩

theorem space {event : Event} {data : Datagram} (run : step d now event = some out)
    (sent : data ∈ out.send) : data.reports.length ≤ out.next.settings.room := by
  obtain ⟨before, same⟩ := selected run sent
  rw [same]
  exact (fits _ _ _).2

/-- Cover both direct and indirect pings. The other slots cannot
carry a second report about C. -/
theorem first {event : Event} {data : Datagram} (run : step d now event = some out)
    (sent : data ∈ out.send) (ping : data.packet = ⟨id.subject, .ping id⟩)
    (room : 0 < out.next.settings.room) (seen : out.next.view id.subject = some row)
    (suspect : row.report.state = .suspect) :
    ∃ rest, data.reports = row.report :: rest ∧ ∀ r ∈ rest, r.subject ≠ id.subject := by
  obtain ⟨before, same⟩ := selected run sent
  have name : row.report.subject = id.subject :=
    eq_of_beq (List.find?_some (p := fun v : View => v.report.subject == id.subject) seen)
  have warn : warning out.next data.packet = some row.report := by
    simp [warning, ping, seen, suspect, guard]

  cases slots : out.next.settings.room with
  | zero => omega
  | succ n =>
    have reports := congrArg Datagram.reports same
    simp only [attach, slots, warn] at reports
    refine ⟨_, reports, ?_⟩

    intro r mem
    obtain ⟨entry, chosen, rfl⟩ := List.mem_map.mp mem
    exact name ▸ bne_iff_ne.mp (List.mem_filter.mp (List.mem_of_mem_take chosen)).2

/-- No other subject on the packet can advance C's incarnation. -/
private theorem others (owner : Owner) (rest : List Report)
    (different : ∀ r ∈ rest, r.subject ≠ owner.node) : rest.foldl Owner.refute owner = owner := by
  induction rest with
  | nil => rfl
  | cons news rest ih =>
    have same : owner.refute news = owner := by
      simp [Owner.refute, different news (by simp)]
    rw [List.foldl_cons, same]
    exact ih fun r mem => different r (by simp [mem])

/-- Apply the warning at C in this receive step. A copy that arrives
after C advances to 8 cannot move it to 9. -/
theorem refutation {sender : Node} {data : Datagram} {version : Nat} {rest : List Report}
    (run : step d now (.receive sender data) = some out)
    (active : d.owner.left = false)
    (reports : data.reports = ⟨d.owner.node, version, .suspect⟩ :: rest)
    (unique : ∀ r ∈ rest, r.subject ≠ d.owner.node) :
    out.next.owner = if version = d.owner.incarnation then
      { d.owner with incarnation := version + 1 } else d.owner := by
  simp [step, Option.bind_eq_some_iff] at run
  obtain ⟨input, prepared, rfl⟩ := run
  simp [Detector.prepare, guard, Option.bind_eq_some_iff] at prepared
  obtain ⟨_, _, rfl⟩ := prepared

  simp only [Detector.finish, reports, List.foldl_cons, Owner.refute, active, true_and, true_or,
    and_true]
  split
  · rename_i current
    subst version
    exact others _ _ unique
  · exact others _ _ unique

/-- Follow one ping from B to C. B and C can use different clocks.
Only delivery and a matching incarnation matter here. -/
theorem delivered {event : Event} {data : Datagram} {c : Detector} {arrival : Nat}
    {reply : Detector.Result} (run : step d now event = some out) (sent : data ∈ out.send)
    (ping : data.packet = ⟨id.subject, .ping id⟩) (room : 0 < out.next.settings.room)
    (seen : out.next.view id.subject = some row)
    (suspect : row.report = ⟨id.subject, c.owner.incarnation, .suspect⟩)
    (target : id.subject = c.owner.node) (active : c.owner.left = false)
    (received : step c arrival (.receive d.peer.localId data) = some reply) :
    reply.next.owner = { c.owner with incarnation := c.owner.incarnation + 1 } := by
  obtain ⟨rest, reports, unique⟩ := first run sent ping room seen (by rw [suspect])
  rw [suspect, target] at reports
  rw [target] at unique

  simpa using refutation received active reports unique

end QuorumKit.SWIM.History.Lifeguard.Buddy
