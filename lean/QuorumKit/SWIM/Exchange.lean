import QuorumKit.SWIM.Gossip

/-!
# How does C learn about a leave after the last send?

A and B spend every gossip attempt during a partition. C rejoins with
an old report in its table. Exchange the full tables at join and on a
periodic timer. Include the rows whose send counts reached the limit.

See SWIM §4.2 on incarnations and Shapiro et al., A comprehensive study
of convergent and commutative replicated data types, §2.3 on state
exchange. The host authenticates reports and saves each new incarnation
before announcing it. A leave ends the identity.
-/

namespace QuorumKit.SWIM

/-- Restart at the latest durable incarnation. A lost disk or a leave
requires a new identity. -/
def Owner.restart (disk : Owner) : Option Owner :=
  if disk.left then none else some { disk with incarnation := disk.incarnation + 1 }

/-- Compare two reports for the same subject. Local timers stay local. -/
def Report.merge (old news : Report) : Report :=
  if news.supersedes old then news else old

/-- Full exchange uses the same receiver as a piggybacked batch. -/
def Gossip.receive (gossip : Gossip) (batch : List Report) : Gossip :=
  batch.foldl Gossip.record gossip

def Gossip.snapshot (gossip : Gossip) : List Report := gossip.entries.map Gossip.Entry.report

def Gossip.exchange (first second : Gossip) : Gossip × Gossip :=
  (first.receive second.snapshot, second.receive first.snapshot)

end QuorumKit.SWIM
