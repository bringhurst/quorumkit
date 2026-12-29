import QuorumKit.HistoryChecks.AtomicRegister

/-!
# Can Bob check an order from the C++ search?

Each line covers one register through one event. A pending write can
explain a later read. A missing field makes the line unreadable.
Try deleting a byte or changing the format number in register.case.
-/

open QuorumKit.HistoryChecks.AtomicRegister

private abbrev Bytes := List UInt8

private def bytes (field : String) : Option Bytes := do
  if field == "-" then return []

  (field.splitOn ",").mapM fun text => do
    let byte ← text.toNat?
    guard (byte < 256)
    return byte.toUInt8

private def event (through : Nat) (field : String) : Option Nat := do
  let position ← field.toNat?
  guard (0 < position ∧ position ≤ through)
  return position

private def operation (through : Nat) : List String → Option (Operation Bytes)
  | ["read", "pending"] => some (.read none)
  | ["read", time, answer] => do
    return .read (some (← event through time, ← bytes answer))
  | ["write", value, "pending"] => do return .write (← bytes value) none
  | ["write", value, time] => do return .write (← bytes value) (some (← event through time))
  | _ => none

private def record (through : Nat) (field : String) : Option (Record Bytes) := do
  let session :: start :: fields := field.splitOn " " | none
  return ⟨← session.toNat?, ← event through start, ← operation through fields⟩

private structure Example where
  through : Nat
  initial : Bytes
  calls : List (Record Bytes)
  order : List Nat
  failure : Option Nat

private def parse (line : String) : Option Example := do
  let "register1" :: endText :: initial :: fields := line.splitOn "|" | none
  let through ← endText.toNat?
  let outcome :: candidate :: rows := fields.reverse | none
  let "order" :: starts := candidate.splitOn " " | none

  let failure ← match outcome.splitOn " " with
    | ["pass"] => some none
    | ["fail", step] => step.toNat?.map some
    | _ => none

  return ⟨through, ← bytes initial, ← rows.reverse.mapM (record through),
    ← starts.mapM (event through), failure⟩

#guard (parse "register1|2|-|1 1 read 2 0|order 1|fail 0").isSome
#guard (parse "register2|2|-|1 1 read 2 0|order 1|pass").isNone
#guard (parse "register1|2|-|1 1 read 2|order 1|pass").isNone
#guard (parse "register1|2|-|1 1 read 2 256|order 1|pass").isNone
#guard (parse "register1|2|-|1 1 read 3 0|order 1|pass").isNone
#guard (parse "register1|2|-|order|fail").isNone

def main (args : List String) : IO Unit := do
  let [file] := args | throw (IO.userError "expected a register.case file")
  let lines ← IO.FS.lines file
  if lines.isEmpty then throw (IO.userError "empty fixture")

  for line in lines, index in [1:lines.size + 1] do
    let some run := parse line | throw (IO.userError s!"line {index}: malformed fixture")
    let result := check run.initial run.calls run.order
    let scope := s!"line {index}, through {run.through}, order {run.order}"

    if result.map Failure.step != run.failure || result.any (·.reason == .malformed) then
      throw (IO.userError s!"{scope}: unexpected result {repr result}")

    match result with
    | none => IO.println s!"{scope}: pass"
    | some problem => IO.println s!"{scope}: step {problem.step}, {repr problem.reason}"
