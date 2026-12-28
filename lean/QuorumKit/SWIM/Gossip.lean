import QuorumKit.SWIM.Reports

/-!
# Which report fits on the next ping?

B has sent the news about C once. D just left. If there's room for
one report, send D's leave first. Each send costs one try, even if
the host loses the packet.

SWIM §4.1 prefers reports sent fewer times. Use one list for all four
states. Break ties in arrival order. The host chooses how many copies
to send and how many reports fit next to each probe message.
-/

namespace QuorumKit.SWIM

structure Datagram where
  packet : Packet
  reports : List Report
  deriving DecidableEq, Repr

structure Gossip.Entry where
  report : Report
  sent : Nat
  deriving DecidableEq, Repr

/-- Keep one entry per subject, including the last report after its
final send. A delayed copy cannot put that report back in circulation. -/
structure Gossip where
  copies : Nat
  entries : List Gossip.Entry := []
  deriving DecidableEq, Repr

namespace Gossip

/-- Pass the local owner's announcement or a remote row after merging.
A replacement starts at the back of the line for its first send. -/
def record (g : Gossip) (news : Report) : Gossip :=
  if ∃ item ∈ g.entries, item.report.subject = news.subject ∧ ¬news.supersedes item.report then
    g
  else
    let others := g.entries.filter fun item => item.report.subject != news.subject
    { g with entries := others ++ [⟨news, 0⟩] }

/-- Stable sort keeps the order in which the current reports arrived. -/
def pending (g : Gossip) : List Entry :=
  let ready := g.entries.filter fun item => item.sent < g.copies
  ready.mergeSort fun a b => a.sent ≤ b.sent

def Entry.charge (batch : List Report) (item : Entry) : Entry :=
  if item.report ∈ batch then { item with sent := item.sent + 1 }
  else item

/-- Call once for each outgoing packet. Only reports travel with it.
Counts, local times and suspicion alarms stay at the sender. -/
def attach (g : Gossip) (room : Nat) (packet : Packet) : Gossip × Datagram :=
  let batch := (g.pending.take room).map Entry.report
  let next := { g with entries := g.entries.map (Entry.charge batch) }

  (next, ⟨packet, batch⟩)

end Gossip
end QuorumKit.SWIM
