import QuorumKit.Raft.History.Snapshot.Grace

/-!
# Can A keep entries 21 through 24 while B loads 20?

At 30 ms A first wants to save 24. Give B ten milliseconds and stop
at 100 bytes, including any fees that have yet to commit.
-/

namespace HistoryTests.CaptureGrace
open QuorumKit.Raft.Capture

private def limits : Grace := ⟨10, 100⟩
private def atCut : Replay := ⟨true, 30, 30, some 99, none⟩

#guard limits.hold atCut .entries == some 40
#guard limits.hold { atCut with now := 39 } .bytes == some 40
#guard limits.hold { atCut with now := 40 } .entries == none
#guard limits.hold { atCut with now := 29 } .entries == none
#guard limits.hold { atCut with active := false } .entries == none
#guard limits.hold { atCut with bytes := none } .entries == none
#guard limits.hold { atCut with bytes := some 100 } .entries == none
#guard limits.hold { atCut with ageDeadline := some 32 } .bytes == some 32
#guard limits.hold { atCut with ageDeadline := some 30 } .bytes == none
#guard limits.hold atCut .age == none
#guard limits.hold atCut .recovered == none
#guard limits.hold atCut .pressure == none
#guard limits.hold atCut .manual == none

-- Neither limit wraps to give the host an alarm in the past.
private def late := { atCut with first := lastTick - 9, now := lastTick - 9 }
#guard limits.hold late .entries == none
#guard limits.hold { late with ageDeadline := some lastTick } .entries == some lastTick

end HistoryTests.CaptureGrace
