import QuorumKit.SWIM.Exchange
import QuorumKit.SWIM.Wire

/-!
# How many ticks does C need to catch up?

Node 9 restarts. Node 10 leaves and 11 takes its address. C has an
old disk and cannot hear either neighbor until tick 3. Give each row
two sends. Predict which reports reach C after the links heal.
-/

open QuorumKit.SWIM

private def alarm : Report := ⟨9, 7, .dead⟩
private def old : List Report := [alarm, ⟨10, 3, .alive⟩]

private def current : IO (List Report) := do
  let some fresh := (Owner.mk 9 7 false).restart | throw (IO.userError "restart")
  return [fresh.report, ⟨10, 3, .left⟩, (Owner.join 11).report]

private def table (rows : List Report) := Gossip.receive { copies := 2 } rows

local instance : Inhabited Gossip := ⟨table []⟩

private def view (gossip : Gossip) : String :=
  let rows := gossip.snapshot.mergeSort (fun first second => first.subject ≤ second.subject)
  String.intercalate "," (rows.map fun report => s!"{report.subject}:{report.incarnation}:{report.state.rank}")

private def exchange (first second : Gossip) : Gossip × Gossip × Nat :=
  let (left, right) := first.exchange second
  let bytes := (first.snapshot ++ second.snapshot).flatMap Wire.report
  (left, right, bytes.length)

private def run (sync trace : Bool) : IO Unit := do
  let latest ← current
  let kind := if sync then "exchange" else "gossip"
  let mut peers := #[table latest, table [], table old]
  let mut bytes := 0
  let mut falseRepairs := 0
  let mut caught := none

  for tick in List.range 9 do
    if tick == 0 && sync then
      let (first, second, cost) := exchange peers[0]! peers[1]!
      peers := peers.set! 0 first |>.set! 1 second
      bytes := bytes + cost

    -- A send spends a try even on a broken link.
    for (sender, receiver) in [(0, 1), (1, 2), (2, 0)] do
      let packet : Packet := ⟨receiver, .ping ⟨sender, 1, tick, receiver⟩⟩
      let (next, message) := peers[sender]!.attach 3 packet
      peers := peers.set! sender next
      let some wire := Wire.encode sender message | throw (IO.userError "encode")
      bytes := bytes + wire.size

      if tick ≥ 3 || (sender != 2 && receiver != 2) then
        peers := peers.set! receiver (peers[receiver]!.receive message.reports)

    if sync && tick > 0 && tick % 2 == 0 then
      let (sender, receiver) := [(1, 2), (0, 1), (2, 0)][(tick / 2 - 1) % 3]!
      let (first, second, cost) := exchange peers[sender]! peers[receiver]!
      bytes := bytes + cost
      if tick ≥ 3 || (sender != 2 && receiver != 2) then
        peers := peers.set! sender first |>.set! receiver second

    -- C has already seen the leave in the exchange run. Delivering the old
    -- disk image again must not bring node 10 back.
    if tick == 7 then peers := peers.set! 2 (peers[2]!.receive old)

    if tick ≥ 3 then
      if peers[2]!.snapshot.contains alarm then falseRepairs := falseRepairs + 1
      if caught.isNone && peers.all (fun gossip => view gossip == view (table latest)) then
        caught := some (tick - 3)

    if trace then
      let views := String.intercalate " " (peers.toList.map view)
      IO.println s!"{kind} {tick} {bytes} {falseRepairs} {views}"

  let delay := (caught.map fun ticks => s!"{ticks} ticks").getD "still stale"
  IO.println s!"{kind}: {delay}, {bytes} bytes, {falseRepairs} false repairs"

def main (args : List String) : IO Unit := do
  for sync in [false, true] do run sync (args == ["--trace"])
