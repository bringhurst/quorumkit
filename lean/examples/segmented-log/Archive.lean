import QuorumKit.SegmentedLog.History.Synced

/-!
# Can yesterday's disk callback finish today's save?

The archive has a snapshot of request 41. The partition sends Alice's
correction in slot 2. Lose power while saving it. The partition sends
the command again. Both saves have job number 1.
-/

open QuorumKit.SegmentedLog QuorumKit.SegmentedLog.Snapshot QuorumKit.SegmentedLog.Callbacks
open QuorumKit.SegmentedLog.Batch (Record)

private def segment : Segment := ⟨7, 0, 1, 0, 1, [1, 2, 3]⟩
private def first : Record := ⟨41, [41], segment.address 0⟩
private def edit : Record := ⟨42, [42, 0, 255], segment.address 1⟩
private def command : Command := ⟨2, .append segment 1 edit⟩

-- Each of the three storage replicas has acknowledged two frames.
-- The archive's local partition journal starts one command behind.
private def writer : Writer segment Record := { issued := [first, edit], counts := fun _ => 2 }
private def prior : State := ⟨1, ⟨segment, segment, [first]⟩, false⟩
private def disk : Host.Store := ⟨⟨⟨1, segment, segment, false, 1, 33⟩, Batch.frame first⟩, [], 1⟩
private def saving : Worker := ⟨disk, prior, ⟨2, 1⟩, .save command⟩
private def pending : Worker := ⟨{ disk with log := [command], committed := 2 }, prior, ⟨2, 2⟩, .apply⟩

-- Prove the retry result for any continuation that reaches an idle
-- worker. Future packet deliveries need their own group decisions.
theorem correction {inputs : List Input} {last : Worker} (packets : Authorized 7 pending inputs)
    (run : inputs.foldlM (Worker.step 7) pending = some last) (idle : last.job = .idle) :
    (History.view last.state.book).lookup 42 [42, 0, 255] = some ⟨7, 1⟩ := by
  have stored : Host.Stored 7 disk prior :=
    ⟨rfl, prior, [], [], by decide, rfl, rfl, by simp, .done⟩
  have commit : prior.book.commit writer 1 = some (⟨segment, segment, [edit, first]⟩, edit) := by decide
  have promise := Worker.after_sync (w := saving) stored rfl commit rfl rfl packets run idle
  exact (promise.retry _ _).mpr ⟨rfl, rfl⟩

private def drive (worker : Worker) (inputs : List Input) : IO Worker := do
  let some next := inputs.foldlM (Worker.step 7) worker | throw (IO.userError "unexpected callback")
  return next

def main : IO Unit := do
  let start : Worker := ⟨disk, prior, ⟨1, 0⟩, .idle⟩
  let again ← drive start [.packet command, .restart false, .packet command, .callback ⟨1, 1⟩ .synced]
  unless again = saving do throw (IO.userError "old callback finished the new save")
  IO.println s!"old callback: disk {again.disk.committed}, applied {again.state.applied}"

  let saved ← drive again [.callback ⟨2, 1⟩ .synced]
  unless saved = pending do throw (IO.userError "lost the synced command")
  IO.println s!"new callback: disk {saved.disk.committed}, applied {saved.state.applied}"

  -- Cut power before application, then again just after the rename.
  -- Two 32-byte frame headers and four payload bytes make up the image.
  let copying ← drive saved [.restart false, .callback ⟨2, 2⟩ .apply, .snapshot,
    .callback ⟨3, 1⟩ (.file (.write 68)), .callback ⟨3, 2⟩ (.file .syncData),
    .callback ⟨3, 3⟩ (.file .syncDirectory), .callback ⟨3, 4⟩ (.file .writeManifest),
    .callback ⟨3, 5⟩ (.file .syncManifest), .callback ⟨3, 6⟩ (.file .rename)]

  for switched in [false, true] do
    let worker ← drive copying [.restart switched, .callback ⟨3, 7⟩ (.file .syncDirectory)]
    let base := worker.disk.base.manifest.applied
    unless worker.job = .idle ∧ base = (if switched then 2 else 1) ∧ worker.state.applied = 2 do
      throw (IO.userError "wrong recovery point")

    let .committed pos := retry worker.state.book.results (some 42) edit.value
      | throw (IO.userError "missing correction")
    unless pos = edit.position do throw (IO.userError "position changed")
    IO.println s!"snapshot {base}: applied {worker.state.applied}, request 42 at ({pos.lineage}, {pos.offset})"
