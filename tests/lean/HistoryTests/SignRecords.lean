import QuorumKit.ABD.History.Records

/-!
# Who sent the last zero?

B forwards C's name for request 258. The name ends with a zero. Check
both records against network-order integers and the Adler-32 from zlib.
Try cutting either record just before that last byte.
-/

open QuorumKit.ABD

namespace SignRecords

private def config : Register := ⟨"sign".toUTF8, 3, .multi, "bytes".toUTF8, "Gale".toUTF8⟩
private def steve : Cell ByteArray := ⟨⟨7, 2⟩, "Steve".toUTF8.push 0⟩
private def disk : Disk ByteArray := ⟨261, 258, 7, steve⟩
private def bob : Request := ⟨1, 258⟩

private def header : ByteArray :=
  ⟨#[0, 0, 0, 4]⟩ ++ "sign".toUTF8 ++ ⟨#[0, 0, 0, 0, 0, 0, 0, 3]⟩ ++
    ⟨#[255, 255, 255, 255, 255, 255, 255, 255]⟩ ++ ⟨#[0, 0, 0, 5]⟩ ++ "bytes".toUTF8 ++
    ⟨#[0, 0, 0, 4]⟩ ++ "Gale".toUTF8 ++ ⟨#[0, 0, 0, 0, 0, 0, 0, 1]⟩

private def pair : ByteArray :=
  ⟨#[0, 0, 0, 0, 0, 0, 0, 7, 0, 0, 0, 0, 0, 0, 0, 2]⟩ ++
    ⟨#[0, 0, 0, 6]⟩ ++ "Steve".toUTF8.push 0

private def image : ByteArray :=
  ⟨#[0, 0, 0, 8]⟩ ++ "AbdDisk1".toUTF8 ++ header ++
    ⟨#[0, 0, 0, 0, 0, 0, 1, 5, 0, 0, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 0, 0, 0, 7]⟩ ++
    pair ++ ⟨#[0, 0, 0, 0, 0x36, 0xee, 0x12, 0x4c]⟩

private def copy : ByteArray :=
  ⟨#[0, 0, 0, 4]⟩ ++ "Abd1".toUTF8 ++ header ++
    ⟨#[3, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 1, 2]⟩ ++ pair

#guard Record.image config 1 disk = image
#guard Record.recover config 1 261 image = some { site := config.site 1, disk }
#guard Record.recover config 1 262 image = none
#guard Record.recover config 0 261 image = none
#guard Record.recover config 1 261 (image.push 0) = none
#guard (List.range image.size).all fun n => (Record.recover config 1 261 (image.extract 0 n)).isNone
#guard (List.range image.size).all fun n =>
  (Record.recover config 1 261 (image.set! n (image[n]! ^^^ 1))).isNone

#guard Record.packet config 1 (.copy bob steve) = copy
#guard Record.decode config 1 copy = some (.copy bob steve)
#guard Record.decode config 2 copy = none
#guard Record.decode config 1 (copy.push 0) = none
#guard (List.range copy.size).all fun n => (Record.decode config 1 (copy.extract 0 n)).isNone
#guard Record.decode config 1 (copy.set! 93 5) = none
#guard Record.decode config 1 (copy.set! 57 5) = none

private def changed : List Register :=
  [{ config with name := "gate".toUTF8 }, { config with size := 4 }, { config with writers := .single 2 },
   { config with encoding := "ascii".toUTF8 }, { config with initial := "Glen".toUTF8 }]

#guard changed.all fun other =>
  (Record.decode other 1 copy).isNone && (Record.recover other 1 261 image).isNone

-- Even with a fresh checksum, B's eight rules out A's eight on B's disk.
private def lower := { disk with reserved := 8, cell.tag := ⟨8, 0⟩ }
#guard Record.recover config 1 261 (Record.image config 1 lower) = none

private def messages : List (Message ByteArray) :=
  [.query bob, .report ⟨2, 7⟩ steve, .copy bob steve, .ack ⟨2, 7⟩ steve.tag ⟨9, 1⟩]

#guard messages.all fun m => Record.decode config 1 (Record.packet config 1 m) == some m

end SignRecords
