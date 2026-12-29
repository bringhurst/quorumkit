import QuorumKit.Zab.Packet

/-!
# Can B print both ZooKeeper edits?

Use a file per Jute record. B and C simulate completed saves in memory.
B sends a Lean ACK. C sends the ACK from the Apache fixture. Try B's
reply twice before counting C. Give B the COMMIT from the fixture.
-/

open QuorumKit.Zab
open System (FilePath)

private def press : Epoch := ⟨0x10203040, 1, [1, 2, 3]⟩

private def readPacket (path : FilePath) : IO Packet := do
  let some packet := Packet.decode (← IO.FS.readBinFile path)
    | throw (IO.userError s!"Invalid ZooKeeper packet in {path}")
  return packet

private def writePacket (path : FilePath) (packet : Packet) : IO Unit := do
  let some data := packet.encode | throw (IO.userError s!"Cannot encode {path}")
  IO.FS.writeBinFile path data

private def exchange (dir : FilePath) : IO Unit := do
  let mut a : Leader press ByteArray := {}
  let mut b : Follower press ByteArray := {}
  let mut c : Follower press ByteArray := {}

  for n in [1, 2] do
    let .proposal tx ← readPacket (dir / s!"proposal{n}")
      | throw (IO.userError "Expected PROPOSAL")
    let some (leader, issued) := a.propose tx.value
      | throw (IO.userError "A refused the edit")
    unless issued.id == tx.id do throw (IO.userError "A assigned a different zxid")
    writePacket (dir / s!"issued{n}") (.proposal issued)

    let some (saved, reply) := b.accept 2 1 tx
      | throw (IO.userError "B refused the proposal")
    writePacket (dir / s!"reply{n}") (.ack reply.id)
    if (leader.commit [reply, reply]).isSome then throw (IO.userError "Counted B twice")

    let some (other, ack) := c.accept 3 1 tx
      | throw (IO.userError "C refused the proposal")
    let .ack id ← readPacket (dir / s!"ack{n}") | throw (IO.userError "Expected ACK")
    unless id == ack.id do throw (IO.userError "C acknowledged a different edit")

    let some (next, committed) := leader.commit [reply, ⟨3, id⟩]
      | throw (IO.userError "A missed a majority")
    writePacket (dir / s!"committed{n}") (.commit committed)

    let .commit notice ← readPacket (dir / s!"commit{n}") | throw (IO.userError "Expected COMMIT")
    unless notice == committed do throw (IO.userError "Different commit order")
    let some (printer, edit) := saved.deliver 1 notice
      | throw (IO.userError "B refused the commit")
    IO.FS.writeBinFile (dir / s!"printed{n}") edit

    a := next
    b := printer
    c := other

-- Bit zero stands for voter 1. The top bit stands for a nonmember.
private def votes (size : Nat) : IO ByteArray := do
  let group : Epoch := { press with voters := List.range' 1 size }
  let some (leader, tx) := ({} : Leader group String).propose "Steve"
    | throw (IO.userError "No proposal")

  let mut results := ByteArray.empty
  for mask in [:2^(size + 1)] do
    let replies := (List.range (size + 1)).filterMap fun i =>
      if mask.testBit i then some (Ack.mk (i + 1) tx.id) else none
    results := results.push (if (leader.commit (replies ++ replies)).isSome then 1 else 0)

  return results

def main (args : List String) : IO Unit := do
  let [path] := args | throw (IO.userError "Expected the packet directory")
  let dir := FilePath.mk path

  if (Packet.decode (← IO.FS.readBinFile (dir / "mixed"))).isSome then
    throw (IO.userError "Accepted two different zxids for the same edit")

  let .ack id ← readPacket (dir / "last") | throw (IO.userError "Expected ACK")
  unless id == ⟨0x7fffffff, 0xfffffffe⟩ do throw (IO.userError "Wrong last zxid")

  exchange dir
  for size in [1:6] do
    IO.FS.writeBinFile (dir / s!"votes{size}") (← votes size)
