import QuorumKit.SegmentedLog.Publication

/-!
# What will the archive find on disk?

Write the actual frame bytes to files for a second decoder. Print the
manifest fields and the first log slot left after each possible power
cut. The text lines describe this test. Only the payload uses `Batch`.
-/

open QuorumKit.SegmentedLog QuorumKit.SegmentedLog.Snapshot
open QuorumKit.SegmentedLog.Batch (Record)

private def segment : Segment := ⟨7, 0, 1, 0, 1, [1, 2, 3]⟩
private def next := segment.successor 2 2 [2, 3, 4]
private def first : Record := ⟨41, [], segment.address 0⟩
private def second : Record := ⟨42, [42, 0, 255], segment.address 1⟩
private def third : Record := ⟨43, [43], next.address 0⟩
private def link := Entry.sealed [first, second] (some next)

private def log : List Command := [
  ⟨1, .append segment 0 first⟩, ⟨2, .append segment 1 second⟩, ⟨3, .stop segment⟩,
  ⟨4, .roll segment link⟩, ⟨5, .append next 0 third⟩, ⟨6, .expire segment link⟩]

private def save (root : System.FilePath) (slot : Nat) : IO Image := do
  let initial : State := ⟨0, ⟨segment, segment, []⟩, false⟩
  let some state := (log.take slot).foldlM State.apply initial | throw (IO.userError "apply")
  let some image := capture state | throw (IO.userError "capture")
  IO.FS.writeBinFile (root / s!"{slot}.data") ⟨image.data.toArray⟩

  let m := image.manifest
  IO.println s!"{m.applied} {m.first.start} {m.active.number} {m.fenced.toNat} {m.count} {m.size}"
  return image

private def install (old target : Image) : IO Unit := do
  let steps : List Action := [.write 1, .write (target.data.length - 1), .syncData, .syncDirectory,
    .writeManifest, .syncManifest, .rename, .syncDirectory, .truncate target.manifest.applied]

  -- The first installation has already discarded its covered commands.
  let remaining := log.drop old.manifest.applied
  for n in List.range (steps.length + 1) do
    let some disk := (steps.take n).foldlM (Install.step target) {} | throw (IO.userError "install")
    for switched in [false, true] do
      let (image, tail) := disk.crash old target remaining switched
      let some loaded := reopen 7 6 image tail | throw (IO.userError "reopen")
      let .committed pos := retry loaded.book.results (some 42) second.value | throw (IO.userError "retry")

      let start := (tail.head?.map Command.slot).getD (loaded.applied + 1)
      IO.println s!"{n} {switched.toNat} {image.manifest.applied} {start} {pos.lineage} {pos.offset}"

def main (args : List String) : IO Unit := do
  let [directory] := args | throw (IO.userError "expected an output directory")
  let initial ← save directory 1
  let stopped ← save directory 3
  let expired ← save directory 6

  install initial stopped
  install stopped expired
