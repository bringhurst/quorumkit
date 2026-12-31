import QuorumKit.HistoryChecks.Proofs.Repair
import QuorumKit.HistoryChecks.Recording

/-!
# May the archive delete copy 10 after host 2 restarts?

The first two disks hold the seal. Add copy 30 and retire 10. A restart
invalidates host 2's last report, including one at the right revision.
-/

namespace HistoryTests.RepairRecording
open QuorumKit.HistoryChecks.Recording

private def run (rows : List String) := check (String.intercalate "\n" rows)

private def initial := ["1 copies 7 0 4 2 0 255", "2 member 10 1", "3 member 20 2"]
private def added := initial ++ ["4 inventory 4 30 3 0 255", "5 publish 4 30 3"]
private def removed := added ++ ["6 inventory 5 20 2 0 255", "7 inventory 5 30 3 0 255", "8 retire 5 10 1"]
private def ready := removed ++ ["9 inventory 6 20 2 0 255", "10 inventory 6 30 3 0 255"]
private def back := ready ++ ["11 down 2", "12 up 2"]

#guard run (ready ++ ["11 delete 6 10 1 0 0", "12 end"]) == .pass
#guard run (back ++ ["13 delete 6 10 1 0 0", "14 end"]) == .conflict 13 "unsafe deletion"
#guard run (back ++ ["13 inventory 6 20 2 0 255", "14 delete 6 10 1 0 0", "15 end"]) == .pass
#guard run (back ++ ["14 delete 6 10 1 0 0", "15 end"]) == .missing 13

-- The starting placement must match the policy. Keep the disk ID and
-- the host ID separate when checking the new placement too.
#guard run ["1 copies 7 0 4 0", "2 end"] == .malformed 1
#guard run ["1 copies 7 0 4 2", "2 member 10 1", "3 member 10 2", "4 end"] == .conflict 3 "duplicate disk or host"
#guard run (initial ++ ["4 inventory 4 20 3 0 255", "5 end"]) == .conflict 4 "copy changed host"
#guard run (initial ++ ["4 inventory 4 30 2 0 255", "5 publish 4 30 2", "6 inventory 5 20 2 0 255",
  "7 inventory 5 30 2 0 255", "8 retire 5 10 1", "9 end"]) == .conflict 8 "unsafe retirement"

-- Losing the report invalidates its reading. The same disk ID must
-- still name the original host after an outage or a directory change.
#guard run (initial ++ ["4 inventory 4 30 3 0 255", "5 down 3", "6 inventory 4 30 4 0 255", "7 end"]) ==
  .conflict 6 "copy changed host"
#guard run (removed ++ ["9 inventory 6 10 4 0 255", "10 end"]) == .conflict 9 "copy changed host"
#guard run (initial ++ ["4 inventory 4 40 4 0 255", "5 inventory 4 30 3 0 255", "6 publish 4 30 3",
  "7 inventory 5 40 1 0 255", "8 end"]) == .conflict 7 "copy changed host"

-- Repeating host 2's report cannot replace the inventory of the spare.
#guard run (initial ++ ["4 publish 4 30 3", "5 end"]) == .conflict 4 "unverified spare"
#guard run (added ++ ["6 inventory 5 20 2 0 255", "7 inventory 5 20 2 0 255", "8 retire 5 10 1", "9 end"]) ==
  .conflict 8 "unsafe retirement"
#guard run (removed ++ ["9 delete 6 10 1 0 0", "10 end"]) == .conflict 9 "unsafe deletion"
#guard run (removed ++ ["9 inventory 5 30 3 0 255", "10 end"]) == .conflict 9 "stale inventory"
#guard run (removed ++ ["9 inventory 6 20 2 0 254", "10 end"]) == .conflict 9 "copy differs from seal"
#guard run (removed ++ ["9 inventory 6 20 2 0 256", "10 end"]) == .malformed 9

-- Changing either the disk or the revision invalidates the delete.
#guard run (ready ++ ["11 delete 6 11 1 0 0", "12 end"]) == .conflict 11 "wrong deletion target"
#guard run (ready ++ ["11 delete 5 10 1 0 0", "12 end"]) == .conflict 11 "wrong deletion target"
#guard run (ready ++ ["11 delete 6 10 1 1 0", "12 end"]) == .conflict 11 "copy still in use"
#guard run (ready ++ ["11 delete 6 10 1 0 1", "12 end"]) == .conflict 11 "copy still in use"
#guard run (ready ++ ["11 end"]) == .conflict 11 "unfinished replacement"
#guard run (ready ++ ["11 delete 6 10 1 0 0", "12 delete 6 10 1 0 0", "13 end"]) == .conflict 12 "event after deletion"

open QuorumKit.HistoryChecks.Repair

-- Follow the last report on disk 20 through an outage. In any accepted
-- run with these final members, a fresh inspection must follow the restart.
private def header : State := { log := 7, segment := 0, revision := 4, required := 2, bytes := [0, 255] }

example {events : List Event} {s t : State} (prefixRun : replay header 2 events = .ok s)
    (keep : Disk.mk 20 2 ∈ s.copies) (unlink : s.step (.delete 6 ⟨10, 1⟩ 0 0) = .ok t) :
    Current events ⟨6, ⟨20, 2⟩, [0, 255]⟩ := by
  obtain ⟨_, _, _, _, _, copies⟩ := deletion rfl rfl prefixRun unlink
  exact (copies.intact _ keep).2

end HistoryTests.RepairRecording
