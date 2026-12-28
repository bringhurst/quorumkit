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
    write (dir / s!"vote{n}") (.ack ack.id)

    let some (committed, id) := issued.commit [ack]
      | throw (IO.userError "Missing commit after the save")
    write (dir / s!"decision{n}") (.commit id)

    let some (next, edit) := saved.deliver 1 id
      | throw (IO.userError "Could not deliver the edit")
    IO.FS.writeBinFile (dir / s!"delivered{n}") edit

    leader := committed
    replica := next
