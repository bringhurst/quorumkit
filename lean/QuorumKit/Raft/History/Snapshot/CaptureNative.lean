import QuorumKit.Raft.Native
import QuorumKit.Raft.History.Snapshot.Capture
import QuorumKit.Raft.History.Snapshot.Demand
import QuorumKit.Raft.History.Snapshot.Grace

/-!
# Can the owner distinguish a missing clock from the last possible tick?

Read both result fields in `quorumkit_raft_snapshot_plan`. A zero in the
clock field means there is no alarm. A timer can reach the last tick.
-/

namespace QuorumKit.Raft.Capture

private def read (action : UInt8) (alarm : UInt64) : Decision :=
  let deadline := if alarm.toNat = 0 then none else some alarm.toNat
  match action with
  | 1 => .unchanged
  | 2 => .clockLimit
  | 3 => .wait deadline false
  | 4 => .wait deadline true
  | 5 => .capture .manual
  | 6 => .capture .pressure
  | 7 => .capture .recovered
  | 8 => .capture .age
  | 9 => .capture .entries
  | 10 => .capture .bytes
  | _ => .invalid

/-- A timer cannot collide with the no-alarm value or wrap in the C result. -/
theorem native_plan (p : Policy) (s : Sample) (request : Request) :
    let result := choose p s request
    read (Native.snapshotAction result) (Native.snapshotDeadline result) = result := by
  dsimp only
  generalize selected : choose p s request = result
  cases result with
  | invalid | unchanged | clockLimit => rfl
  | capture why => cases why <;> rfl
  | wait whenDue missing =>
    cases whenDue with
    | none => cases missing <;> rfl
    | some tick =>
      -- Only the ordinary policy arms timers. The proof of wait_deadline
      -- uses the checked sum of the first change time and the age limit.
      have timed : choose p s .routine = .wait (some tick) missing := by
        cases request with
        | routine => exact selected
        | manual | pressure =>
          unfold choose at selected
          split at selected <;> first | contradiction | split at selected <;> contradiction
      obtain ⟨_, future, fits⟩ := wait_deadline timed
      have exactTick : tick.toUInt64.toNat = tick := by
        apply UInt64.toNat_ofNat_of_lt'
        exact Nat.lt_of_le_of_lt fits (by decide : lastTick < UInt64.size)
      have positive : tick ≠ 0 := by omega
      cases missing <;> simp [Native.snapshotAction, Native.snapshotDeadline, read, exactTick, positive]

/-- The C caller passes one change tag and a millisecond field. The
field has meaning only for a timer started on this open. -/
inductive Stamp where
  | quiet
  | recovered
  | timed

def Stamp.code : Stamp → UInt8
  | .quiet => 0
  | .recovered => 1
  | .timed => 2

def Stamp.change (tick : UInt64) : Stamp → Change
  | .quiet => .quiet
  | .recovered => .recovered
  | .timed => .since tick.toNat

def Request.code : Request → UInt8
  | .routine => 0
  | .manual => 1
  | .pressure => 2

/-- Reconstruct the whole host observation from the public fields. In
particular the cut and the pending timestamp use different arguments. -/
theorem native_inputs (entries bytes age gap base applied size oldest now : UInt64)
    (byCount bySize byAge known : Bool) (stamp : Stamp) (request : Request) :
    let policy : Policy := ⟨if byCount then some entries.toNat else none,
      if bySize then some bytes.toNat else none, if byAge then some age.toNat else none, gap.toNat⟩
    let sample : Sample := ⟨base.toNat, applied.toNat, if known then some size.toNat else none,
      stamp.change oldest, now.toNat⟩
    Native.snapshotPlan entries bytes age gap base applied size oldest now byCount bySize byAge known
      stamp.code request.code = choose policy sample request := by
  -- Check both tags for arbitrary counters, limits and availability bits.
  cases stamp <;> cases request <;> rfl

/-- In particular a zero byte count can come from a present field. -/
theorem native_measurement (size : UInt64) :
    Native.optionalCount true size = some size.toNat ∧ Native.optionalCount false size = none := by
  exact ⟨rfl, rfl⟩

private def readOrder (code : UInt8) (wanted : UInt64) : Order :=
  let place := match code with
    | 1 => Place.behind
    | 2 => Place.covered
    | 3 => Place.join
    | 4 => Place.defer
    | 5 => Place.ready
    | _ => Place.invalid
  ⟨place, wanted.toNat⟩

/-- The owner can reconstruct the decision and the next queue from
both C fields. This includes a refusal at the last unsigned index. -/
theorem native_order (base applied running wanted minimum : UInt64) :
    let d : Demand := ⟨base.toNat, applied.toNat, running.toNat, wanted.toNat⟩
    let order := Native.snapshotOrder base applied running wanted minimum
    readOrder (Native.snapshotPlace order) (Native.snapshotWanted order) = d.request minimum.toNat := by
  let d : Demand := ⟨base.toNat, applied.toNat, running.toNat, wanted.toNat⟩
  -- On invalid input the queue keeps its old word. Otherwise a missing
  -- request cannot increase it and an accepted one fits below applied.
  have fits : (d.request minimum.toNat).wanted < UInt64.size := by
    have old : d.wanted < UInt64.size := UInt64.toNat_lt wanted
    by_cases valid : d.valid
    · by_cases reached : minimum.toNat ≤ d.applied
      · exact Nat.lt_of_le_of_lt (Demand.coalesced valid reached).1 (UInt64.toNat_lt applied)
      · by_cases legal : minimum.toNat ≤ lastCut
        · rw [Demand.behind valid (Nat.lt_of_not_ge reached) legal]
          dsimp only [Demand.pending]
          split
          · decide
          · exact old
        · simp [Demand.request, Nat.lt_of_not_ge legal, old]
    · simp [Demand.request, valid, old]
  change readOrder (Native.snapshotPlace (d.request minimum.toNat))
    (Native.snapshotWanted (d.request minimum.toNat)) = d.request minimum.toNat
  generalize h : d.request minimum.toNat = result at fits ⊢
  obtain ⟨place, index⟩ := result
  have same : index.toUInt64.toNat = index := UInt64.toNat_ofNat_of_lt' fits
  cases place <;> simp [Native.snapshotPlace, Native.snapshotWanted, readOrder, same]

/-- A hold can expire at the last tick. A zero result always means
release, including on a pressure cut or an unrepresentable deadline. -/
theorem native_grace (delay limit first now applied waiting oldest age : UInt64)
    (active known : Bool) (why : Trigger) :
    let limits : Grace := ⟨delay.toNat, limit.toNat⟩
    let r : Replay := ⟨active, first.toNat, now.toNat,
      if known then some (applied.toNat + waiting.toNat) else none,
      if age = 0 then none else some (oldest.toNat + age.toNat)⟩
    let tick := Native.snapshotGrace delay limit first now applied waiting oldest age active known
      (Native.snapshotAction (.capture why))
    (if tick = 0 then none else some tick.toNat) = limits.hold r why := by
  intro limits r tick
  have same : tick = ((limits.hold r why).getD 0).toUInt64 := by
    cases why <;> rfl
  rw [same]
  cases wait : limits.hold r why with
  | none => rfl
  | some wake =>
    -- The checked alarm is later than now and fits in an unsigned word.
    obtain ⟨_, _, _, _, future, fits, _⟩ := Grace.held wait
    have exactTick : wake.toUInt64.toNat = wake :=
      UInt64.toNat_ofNat_of_lt' (Nat.lt_of_le_of_lt fits (by decide : lastTick < UInt64.size))
    have nonzero : wake.toUInt64 ≠ 0 := by
      intro zero
      rw [zero] at exactTick
      exact (Nat.ne_of_lt (Nat.zero_lt_of_lt future)) exactTick
    simp [nonzero, exactTick]

end QuorumKit.Raft.Capture
