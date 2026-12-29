import QuorumKit.SWIM

/-!
# Can a reply reach A without the news?

The front desk suspects the upstairs printer. Let the back desk B
reach it and forward the ACK. Give B one slot for gossip, then none.
Which run leaves the printer marked dead?
Run `lake env lean --run lean/examples/swim/Gossip.lean`.
-/

open QuorumKit.SWIM

private def a : Peer := { localId := 1, boot := 1 }
private def b : Peer := { localId := 2, boot := 1 }
private def c : Peer := { localId := 3, boot := 1 }
private def empty : Gossip := { copies := 2 }

private def send (step : Step) (to : Peer) (g : Gossip) (room : Nat) :
    Option (Gossip × Datagram) := do
  let [packet] := step.send | none
  guard (packet.to == to.localId)
  return g.attach room packet

private def printer (room : Nat) : Option (Observation × View) := do
  let owner := Owner.join c.localId
  let waiting ← View.watch a.localId 10 20 { owner.report with state := .suspect }
  let alarm ← waiting.alarm

  -- Drop the direct ping. A has already spent one of its two tries.
  let start ← a.probe 10 c.localId [b.localId] 3 10
  let (atA, _) ← send start c (empty.record waiting.report) 1
  let ask := start.next.timeout 13 (← start.next.timer)
  let (atA, request) ← send ask b atA 1
  guard atA.pending.isEmpty

  let ping := b.receive 14 a.localId request.packet.message
  let [rumor] := request.reports | none
  let seen ← View.watch b.localId 14 20 rumor
  let (atB, forwarded) ← send ping c (empty.record seen.report) 1

  let ack := c.receive 15 b.localId forwarded.packet.message
  -- The ping earns an ACK. The suspicion on it earns a new incarnation.
  let answer := forwarded.reports.foldl Owner.refute owner
  let (_, reply) ← send ack b (empty.record answer.report) 1

  let relay := ping.next.receive 16 c.localId reply.packet.message
  let [news] := reply.reports | none
  let heard := seen.merge 16 news

  -- Change only this hop. With zero slots the ACK still reaches A.
  let (_, back) ← send relay ask.next (atB.record heard.report) room

  let result ← (ask.next.receive 17 b.localId back.packet.message).result

  -- The probe started at 0. Only news about 1 can retire the alarm for 0.
  let row := back.reports.foldl (fun v r => v.merge 17 r) waiting
  let next := row.observe waiting.report.incarnation result
  return (result, next.expire 30 alarm)

def main : IO Unit := do
  let some (ack, heard) := printer 1 | throw (IO.userError "Missing answer")
  let some (plain, lost) := printer 0 | throw (IO.userError "Missing plain ACK")
  unless ack == plain && ack.outcome == .answered (some b.localId) &&
      heard.report == ⟨3, 1, .alive⟩ && lost.report == ⟨3, 0, .dead⟩ do
    throw (IO.userError "Unexpected report about C")

  IO.println s!"{ack.observedAt} ms: A gets the ACK in both runs"
  IO.println s!"{heard.observedAt} ms: One slot. A sees C alive at {heard.report.incarnation}"
  IO.println s!"{lost.observedAt} ms: No room. A marks C dead at {lost.report.incarnation}"
