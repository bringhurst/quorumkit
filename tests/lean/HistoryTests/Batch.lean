import QuorumKit.SegmentedLog.History.Batch

/-!
# Cut the last frame after each byte

The first record is empty. The next starts with a zero. A torn tail
never changes either payload or the position of the following record.
-/

namespace HistoryTests.Batch
open QuorumKit.SegmentedLog QuorumKit.SegmentedLog.Batch

private def segment : Segment := ⟨7, 3, 11, 70, 1, [1, 2, 3]⟩
private def first : Record := ⟨41, [], segment.address 0⟩
private def second : Record := ⟨42, [0, 255, 42], segment.address 1⟩
private def third : Record := ⟨43, [43], segment.address 2⟩
private def disk : Disk segment 2 Record := ⟨[first], [second, third], false⟩
private def saved := disk.flushBatch 1
private def files : Files := ⟨⟨segment, 2, 2, 67, false⟩, frame first ++ frame second, [0, 32]⟩

#guard prepare saved == some files
#guard (pack [{ first with request := 2 ^ 64 }]).isNone
#guard (pack [{ first with position := ⟨2 ^ 64, 70⟩ }]).isNone
#guard (pack [{ first with position := ⟨7, 2 ^ 64⟩ }]).isNone
#guard (unpack (frame second ++ [1, 2])) == some (second, [1, 2])

-- A short file behind the published boundary cannot be opened. A short
-- write after it can be discarded, along with every speculative index row.
#guard (List.range files.marker.size).all fun cut =>
  (recover segment 2 { files with data := files.data.take cut }).isNone
#guard (List.range ((frame third).length + 1)).all fun cut =>
  let torn := { files with data := files.data ++ (frame third).take cut, index := [0, 32, 67, 100] }
  recover segment 2 torn == some (saved.recover, [0, 32])

-- Even an intact earlier copy cannot stand in for a replacement disk.
#guard (recover segment 3 files).isNone
#guard (recover { segment with generation := 12 } 2 files).isNone
#guard (recover segment 2 { files with marker.count := 1 }).isNone
#guard (recover segment 2 { files with marker.count := 3 }).isNone
#guard (recover segment 2 { files with marker.size := 66 }).isNone

-- All four fields and both byte counts still fit. A stale file from
-- another log, a gap or a repeated request must not earn an ACK.
private def rejects (wrong : Record) : Bool :=
  let bad := { files with data := frame first ++ frame wrong }
  let foreign : Disk segment 2 Record := { saved := [first, wrong] }
  (recover segment 2 bad).isNone && (prepare foreign).isNone

#guard rejects { second with position.lineage := 8 }
#guard rejects { second with position.offset := 72 }
#guard rejects { second with position.offset := 70 }
#guard rejects { second with request := 41 }
#guard (recover segment 4 { files with marker.peer := 4 }).isNone
#guard (prepare (segment := segment) (peer := 4) {}).isNone

-- The fence and the third frame become visible in one publication.
#guard (do
  let (frozen, report) ← disk.freeze segment
  let image ← prepare frozen
  let (loaded, index) ← recover segment 2 { image with index := [] }
  return loaded.fenced && loaded.saved == report.records && index == [0, 32, 67] &&
    (loaded.stage 1 ⟨segment, 3, third⟩).isNone) == some true

end HistoryTests.Batch
