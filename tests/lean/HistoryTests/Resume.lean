import QuorumKit.Sharding.History.Resume

/-!
# Where does Bob resume the audit of file 1042?

Alice corrected the goose's name before the district split. The west
and east offices each recorded a visit in their own logs. Bob opens the
file after the merge. He must read the correction before the west visit.
The east visit belongs to file 1046.
-/

namespace HistoryTests.Resume
open QuorumKit.Sharding

private def district : Range 2048 := { keys := ⟨1040, 1048⟩, tip := (7, 2) }
private def west : Range 2048 := ⟨⟨1040, 1044⟩, (8, 1), district.finish, some 50⟩
private def east : Range 2048 := ⟨⟨1044, 1048⟩, (9, 1), district.finish, some 50⟩
private def merged : Range 2048 :=
  ⟨district.keys, (10, 1), .fork west.keys west.finish east.finish, none⟩

-- The directory creates empty logs. Each new owner writes one record
-- before the next change. Appending leaves its parent links alone.
example : Range.Follows 1042 district merged := by
  have split : district.divide 50 8 9 =
      some ({west with tip := (8, 0)}, {east with tip := (9, 0)}) := by decide
  have joined : west.merge east 10 = some {merged with tip := (10, 0)} := by decide
  have first : Range.Follows 1042 district west :=
    .handoff .here (Range.inherit_split split 1042).1

  rcases Range.inherit_merge joined 1042 (by decide) with left | right
  · exact .handoff first left.2
  · exact False.elim ((by decide : ¬ east.keys.contains 1042) right.1)

private def restartAt : Checkpoint := ⟨7, 1⟩
private def expected : List Window := [⟨7, 1, 2⟩, ⟨8, 0, 1⟩, ⟨10, 0, 1⟩]

#guard merged.resume 1042 restartAt == some expected
#guard expected.flatMap Window.positions == [⟨7, 1⟩, ⟨8, 0⟩, ⟨10, 0⟩]

-- Both children have an offset zero. Only the west child's position
-- appears on this path, and the merged log has a fresh ID of its own.
example : (expected.flatMap Window.positions).Nodup := by
  have plan : restartAt.plan (merged.finish.path 1042) = some expected := by decide
  exact (Checkpoint.unread plan (by decide)).1

-- Skip a consumed parent and an empty child in a single read.
#guard (Checkpoint.plan ⟨7, 2⟩ [(7, 2), (8, 0), (10, 1)]).map (List.flatMap Window.positions) ==
  some [⟨10, 0⟩]

#guard merged.resume 1046 restartAt == some [⟨7, 1, 2⟩, ⟨9, 0, 1⟩, ⟨10, 0, 1⟩]
#guard (merged.resume 1042 ⟨9, 0⟩).isNone
#guard (merged.resume 1042 ⟨7, 3⟩).isNone
#guard (east.resume 1042 restartAt).isNone

private def fetch (w : Window) : Option (List String) :=
  match w with
  | ⟨7, 1, 2⟩ => some ["Steve"]
  | ⟨8, 0, 1⟩ => some ["west visit"]
  | ⟨9, 0, 1⟩ => some ["east visit"]
  | ⟨10, 0, 1⟩ => some ["printed"]
  | _ => none

#guard Window.collect fetch expected == some ["Steve", "west visit", "printed"]
#guard (Window.collect (fun w => if w.log = 7 then none else fetch w) expected).isNone
#guard (Window.collect (fun w => if w.log = 8 then some [] else fetch w) expected).isNone
#guard (Window.collect (fun w => if w.log = 8 then some ["a", "b"] else fetch w) expected).isNone

-- The archive may already have removed all of log 7. A checkpoint
-- just past its last record can still reach log 8 without opening 7.
#guard (merged.resume 1042 ⟨7, 2⟩ >>= Window.collect fetch) == some ["west visit", "printed"]
#guard (merged.resume 1042 ⟨10, 1⟩ >>= Window.collect fetch) == some []

private def lookup (key : Fin 2048) (request log : Nat) : Lookup String :=
  if key = 1042 ∧ request = 42 ∧ log = 7 then .saved 1 "Steve" else .absent

#guard merged.retry 1042 42 "Steve" lookup == .committed 7 1
#guard merged.retry 1042 42 "Shirley" lookup == .conflict
#guard merged.retry 1042 43 "Steve" lookup == .fresh
#guard east.retry 1042 42 "Steve" lookup == .unknown
#guard merged.retry 1042 42 "Steve" (fun _ _ log => if log = 7 then .unavailable else .absent) == .unknown
#guard merged.retry 1042 42 "Steve" (fun _ _ _ => .saved 2 "Steve") == .unknown

end HistoryTests.Resume
