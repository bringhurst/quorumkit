import QuorumKit.SWIM.Detector

/-!
# Will C hear the suspicion on B's next ping?

B has used its last gossip copy about C. A asks B to ping C. Put
B's suspicion first so C can refute it as soon as the ping arrives.

Lifeguard §IV-C calls this the Buddy System. Give each ping room for
at least one report. Start with live rows. Assume honest peers,
authenticated senders and one local monotone clock per desk.
-/

namespace QuorumKit.SWIM.Lifeguard.Buddy

/-- Both a direct probe and a helper's probe send a ping to the subject.
Look up the row after processing any news on the helper request. -/
def warning (d : Detector) (packet : Packet) : Option Report := do
  let .ping id := packet.message | none
  guard (id.subject = packet.to)

  let row ← d.view packet.to
  guard (row.report.state = .suspect)
  return row.report

/-- Give the first slot to the warning even after its last ordinary
send. Charge it on every ping. Fill the rest in SWIM's usual order. -/
def attach (d : Detector) (g : Gossip) (packet : Packet) : Gossip × Datagram :=
  match d.settings.room, warning d packet with
  | room + 1, some news =>
    let others := g.pending.filter fun e => e.report.subject != news.subject
    let batch := news :: (others.take room).map Gossip.Entry.report
    let next := { g with entries := g.entries.map (Gossip.Entry.charge batch) }

    (next, ⟨packet, batch⟩)
  | _, _ => g.attach d.settings.room packet

def pack (d : Detector) (g : Gossip) : List Packet → Gossip × List Datagram
  | [] => (g, [])
  | packet :: rest =>
    let (after, data) := attach d g packet
    let (next, more) := pack d after rest

    (next, data :: more)

/-- Leave SWIM's event checks, timers and replies in place. Defer
report selection until the new rows are ready. -/
def step (d : Detector) (now : Nat) (event : Event) : Option Detector.Result := do
  let input ← d.prepare now event
  let out := d.finish now { input with probe := { input.probe with send := [] } }

  let (gossip, send) := pack out.next out.next.gossip input.probe.send
  return { out with next := { out.next with gossip }, send }

end QuorumKit.SWIM.Lifeguard.Buddy
