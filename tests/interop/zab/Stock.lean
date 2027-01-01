import QuorumKit.Zab.Packet

/-!
# What did ZooKeeper write for the first page?

Replay a fresh ZooKeeper primary's first four proposals. One voter
fills both roles. Its own ACK follows a simulated save. Give the
resulting transactions back to ZooKeeper for replay.
-/

open QuorumKit.Zab
open System (FilePath)

private def first : Epoch := ⟨1, 1, [1]⟩

private def write (path : FilePath) (packet : Packet) : IO Unit := do
  let some bytes := packet.encode | throw (IO.userError s!"Cannot encode {path}")
  IO.FS.writeBinFile path bytes

-- Read the saved edits again. A second COMMIT can arrive before the
-- first. The printer must still start with the first saved record.
private def deliver (dir : FilePath) : IO Unit := do
  let saved ← [1, 2, 3, 4].mapM fun n => IO.FS.readBinFile (dir / s!"saved{n}")
  let mut printer : Follower first ByteArray := { saved }
  let some (.commit second) := Packet.decode (← IO.FS.readBinFile (dir / "decision2"))
    | throw (IO.userError "Missing second COMMIT")
  if (printer.deliver 1 second).isSome then throw (IO.userError "Delivered transaction 2 before 1")

  for n in [1:5] do
    let some (.commit id) := Packet.decode (← IO.FS.readBinFile (dir / s!"decision{n}"))
      | throw (IO.userError s!"Missing COMMIT {n}")
    let some (next, edit) := printer.deliver 1 id
      | throw (IO.userError "Could not deliver the edit")
    IO.FS.writeBinFile (dir / s!"delivered{n}") edit
    printer := next

def main (args : List String) : IO Unit := do
  let [path] := args | throw (IO.userError "Expected the packet directory")
  let dir := FilePath.mk path
  let mut leader : Leader first ByteArray := {}
  let mut replica : Follower first ByteArray := {}

  for n in [1:5] do
    let data ← IO.FS.readBinFile (dir / s!"stock{n}")
    let some (.proposal tx) := Packet.decode data
      | throw (IO.userError s!"Invalid ZooKeeper proposal {n}")
    let some (issued, proposal) := leader.propose tx.value
      | throw (IO.userError "Could not issue the edit")
    unless proposal == tx do throw (IO.userError s!"Different zxid at proposal {n}")

    let some (saved, ack) := replica.accept 1 1 tx
      | throw (IO.userError "Could not save the edit")
    -- These files record the simulated save before the primary's ACK.
    -- Java checks each one against the actual ZooKeeper transaction log.
    let some edit := saved.saved[n - 1]? | throw (IO.userError "Missing saved transaction")
    IO.FS.writeBinFile (dir / s!"saved{n}") edit
    write (dir / s!"vote{n}") (.ack ack.id)

    let some (committed, id) := issued.commit [ack]
      | throw (IO.userError "Missing commit after the save")
    write (dir / s!"decision{n}") (.commit id)

    leader := committed
    replica := saved

  deliver dir
