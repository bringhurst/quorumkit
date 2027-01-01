/-!
# When should the voter freeze another snapshot?

A has applied two fees since its last cut. The operator normally waits for
four entries. The first fee has waited ten seconds. An age limit of ten
seconds requests a cut now, even if neither size limit has fired.

This is local scheduling. The owner must finish application, reserve space
and freeze the state through the same applied index. Publication and the
log edit still follow Raft §7. No timer or threshold can establish a commit.
-/

namespace QuorumKit.Raft.Capture

/-- A cut needs a successor in the signed file index. -/
def lastCut : Nat := 2^63 - 2

/-- The owner uses unsigned millisecond ticks on one open voter. -/
def lastTick : Nat := 2^64 - 1

structure Policy where
  entries : Option Nat := none
  bytes : Option Nat := none
  ageMs : Option Nat := none
  gap : Nat := 1
  deriving Repr

/-- The age of the oldest applied command or configuration above the
cut. A no-op adds a log entry without starting an age timer. Reopening
loses the old monotone clock, so request one early check on recovery. -/
inductive Change where
  | quiet
  | recovered
  | since (tick : Nat)
  deriving Repr, DecidableEq

structure Sample where
  base : Nat
  applied : Nat
  bytes : Option Nat
  change : Change
  now : Nat
  deriving Repr

inductive Request where
  | routine
  | manual
  | pressure
  deriving Repr, DecidableEq

inductive Trigger where
  | manual
  | pressure
  | recovered
  | age
  | entries
  | bytes
  deriving Repr, DecidableEq

inductive Decision where
  | invalid
  | unchanged
  | clockLimit
  | wait (deadline : Option Nat) (missingBytes : Bool)
  | capture (why : Trigger)
  deriving Repr, DecidableEq

private def legal (maximum : Nat) (limit : Option Nat) : Bool :=
  limit.all fun value => 0 < value && value ≤ maximum

/-- Disabled limits are absent. A present zero is a configuration error. -/
def Policy.valid (p : Policy) : Bool :=
  legal lastCut p.entries && legal lastTick p.bytes && legal lastTick p.ageMs &&
    0 < p.gap && p.gap ≤ lastCut

def Sample.valid (s : Sample) : Bool :=
  s.base ≤ s.applied && s.applied ≤ lastCut && s.now ≤ lastTick &&
    s.bytes.all (· ≤ lastTick) &&
    match s.change with
    | .quiet => true
    | .recovered => s.base < s.applied
    | .since tick => tick ≤ s.now && s.base < s.applied

/-- Count only applied work strictly above the inclusive base. -/
def Sample.entries (s : Sample) : Nat := s.applied - s.base

/-- Compute in naturals. Check the result before giving a tick to the host. -/
def deadline (p : Policy) (s : Sample) : Option Nat :=
  match p.ageMs, s.change with
  | some limit, .since tick => some (tick + limit)
  | _, _ => none

/-- Count and byte limits are alternatives. Missing bytes never count as
zero. The owner can still use a known count or a due age limit. -/
def routine (p : Policy) (s : Sample) : Decision :=
  let alarm := deadline p s
  if p.ageMs.isSome && s.change == .recovered then .capture .recovered
  else if alarm.any (· ≤ s.now) then .capture .age
  else if p.gap ≤ s.entries && p.entries.any (· ≤ s.entries) then .capture .entries
  else if p.gap ≤ s.entries && p.bytes.any (fun limit => s.bytes.any (limit ≤ ·)) then .capture .bytes
  else if alarm.any (lastTick < ·) then .clockLimit
  else .wait alarm (p.bytes.isSome && s.bytes.isNone)

/-- Check the view before subtraction. A manual or pressure request may
bypass the routine gap. Even under pressure, never reuse an old cut. -/
def choose (p : Policy) (s : Sample) (request : Request) : Decision :=
  if !p.valid || !s.valid then .invalid
  else if s.applied = s.base then .unchanged
  else match request with
    | .routine => routine p s
    | .manual => .capture .manual
    | .pressure => .capture .pressure

end QuorumKit.Raft.Capture
