import QuorumKit.BPCon.History.Records

/-!
# Can A send its disk as a report?

A voted in ballot two. Its disk says Steve in two. A's earlier promise
for two had to leave that vote out. Try changing the kind byte on the
disk and using it as a report for the same ballot.
-/

namespace HistoryTests.Images

open QuorumKit.BPCon QuorumKit.BPCon.Native

private def keys : ByteArray := ⟨Array.replicate 32 7⟩
private def moon : Drawing := ⟨"moon".toUTF8, 7, keys, 3⟩
private def name := "Steve".toUTF8 ++ ⟨#[0]⟩
private def steve : Choice ByteArray := ⟨2, name⟩
private def empty : Choice ByteArray := ⟨1, ByteArray.empty⟩
private def disk : Disk ByteArray := ⟨2, some steve, [steve, empty]⟩
private def image : Image := ⟨moon, 0, disk⟩

private def header (kind ballot : UInt8) := "QuorumKit/BPCon/1/voter/".toUTF8 ++ ⟨#[kind, 4]⟩ ++
  "moon".toUTF8 ++ ⟨#[0, 0, 0, 0, 0, 0, 0, 7, 1]⟩ ++ keys ++
  ⟨#[0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, ballot]⟩
private def entry : ByteArray := ⟨#[0, 0, 0, 0, 0, 0, 0, 2, 0, 6]⟩ ++ name
private def columns : ByteArray := ⟨#[1]⟩ ++ entry ++ entry ++ ⟨#[0, 0, 0, 0, 0, 0, 0, 1, 0, 0]⟩
private def bytes : ByteArray := ⟨#[0, 2]⟩ ++ header 4 2 ++ columns

#guard image.bytes = bytes
#guard Image.read moon 0 bytes = some disk
#guard Image.read moon 0 (⟨#[0, 0]⟩ ++ header 4 0 ++ ⟨#[0]⟩) = some {}
#guard Image.read moon 0 ByteArray.empty = none
#guard Image.read moon 0 (bytes ++ ⟨#[0]⟩) = none
#guard Image.read { moon with slot := 4 } 0 bytes = none
#guard Image.read moon 0 (⟨#[0, 2]⟩ ++ header 4 1 ++ columns) = none
#guard Image.read moon 0 (⟨#[1, 2]⟩ ++ header 4 2 ++ columns) = none
#guard Image.read moon 0 (⟨#[0, 0]⟩ ++ header 4 2 ++ ⟨#[2]⟩) = none
#guard Image.read moon 0 (⟨#[0, 2]⟩ ++ header 4 2 ++ ⟨#[0]⟩ ++ entry ++ entry) = none

-- The next ballot can start with zero, A's voter number. A final
-- voter byte alone could hide a cut just before the last approval.
#guard (List.range bytes.size).all fun n => (Image.read moon 0 (bytes.extract 0 n)).isNone

private def row : Report ByteArray := ⟨0, 3, some steve, [steve, empty]⟩

#guard Answer.read moon 0 (header 4 2 ++ columns) = none
#guard Answer.read moon 0 (header 3 2 ++ columns) = none
#guard Answer.read moon 0 (header 3 3 ++ columns) = some row
#guard Answer.read moon 1 (header 3 3 ++ columns) = none
#guard Answer.read moon 0 (header 3 3 ++ ⟨#[0]⟩) = some ⟨0, 3, none, []⟩
#guard Answer.read moon 0 (header 3 3 ++ ⟨#[1]⟩) = none
#guard Answer.read moon 0 (header 3 3 ++ ⟨#[1, 0, 0, 0, 0, 0, 0, 0, 1, 4, 1]⟩) = none

-- Put a full vote and all sixteen approvals on the last voter's disk.
private def full : Image :=
  let labels := (List.range 64).flatMap fun i => List.replicate 32 (UInt8.ofNat i)
  let drawing : Drawing := ⟨⟨Array.replicate 255 1⟩, 1, ⟨labels.toArray⟩, 1⟩
  let choices := (List.range 16).reverse.map fun i =>
    ⟨i + 1, ⟨Array.replicate 1024 (UInt8.ofNat i)⟩⟩
  ⟨drawing, 63, ⟨16, choices.head?, choices⟩⟩

#guard full.bytes.size = 19935
#guard Image.read full.drawing 63 full.bytes = some full.disk
#guard Image.read full.drawing 63 (full.bytes.push 0) = none

end HistoryTests.Images
