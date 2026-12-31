/-!
# Which copies were still readable at deletion?

Follow one replacement of a live, sealed segment. The recorder takes
an inventory under the lock that protects each directory change and the
final unlink. A host outage invalidates its reports. Every directory
change starts a new round of checks, even on machines that stayed up.
-/

namespace QuorumKit.HistoryChecks.Repair

structure Disk where
  id : Nat
  host : Nat
  deriving DecidableEq, Repr

structure Report where
  revision : Nat
  disk : Disk
  bytes : List Nat
  deriving DecidableEq, Repr

inductive Event where
  | member (disk : Disk)
  | inventory (report : Report)
  | down (host : Nat)
  | up (host : Nat)
  | publish (revision : Nat) (spare : Disk)
  | retire (revision : Nat) (target : Disk)
  | delete (revision : Nat) (target : Disk) (readers repairs : Nat)
  deriving DecidableEq, Repr

inductive Phase where
  | initial
  | published (spare : Disk)
  | retired (target : Disk)
  | done
  deriving DecidableEq, Repr

/-- The starting directory has exactly `required` copies. The recording
covers one log and segment. Their IDs scope all disk reports in the file. -/
structure State where
  log : Nat
  segment : Nat
  revision : Nat
  required : Nat
  bytes : List Nat
  copies : List Disk := []
  reports : List Report := []
  locations : List Disk := []
  offline : List Nat := []
  phase : Phase := .initial

/-- An old inventory cannot authorize a new directory change. Restart
also discards every report from the machine that went offline. -/
def Event.reportsAfter (event : Event) (reports : List Report) : List Report :=
  match event with
  | .inventory report => report :: reports
  | .down host => reports.filter (·.disk.host != host)
  | .publish .. | .retire .. => []
  | _ => reports

/-- Copy IDs name one host for the whole recording. Keep this index
when an outage or a new revision clears the inventory. -/
def Event.locationsAfter (event : Event) (locations : List Disk) : List Disk :=
  match event with
  | .member disk => locations.insert disk
  | .inventory report => locations.insert report.disk
  | _ => locations

namespace State

def verified (s : State) (disk : Disk) : Bool :=
  decide (disk.host ∉ s.offline ∧ Report.mk s.revision disk s.bytes ∈ s.reports)

/-- Count members of the resulting directory. A duplicate report cannot
stand in for another disk. Two disks on one host share its fate. -/
def covered (s : State) (keep : List Disk) : Bool :=
  decide (s.required ≤ keep.length ∧ (keep.map Disk.id).Nodup ∧ (keep.map Disk.host).Nodup) &&
    keep.all s.verified

def publish (s : State) (revision : Nat) (spare : Disk) : Except String State :=
  if s.phase ≠ .initial ∨ s.revision ≠ revision ∨ spare.id ∈ s.copies.map Disk.id then
    .error "wrong replacement"
  else if !s.verified spare then .error "unverified spare"
  else .ok { s with revision := revision + 1, copies := spare :: s.copies, phase := .published spare }

def retire (s : State) (revision : Nat) (target : Disk) : Except String State :=
  let keep := s.copies.erase target
  if s.revision ≠ revision ∨ target ∉ s.copies ∨ target.id ∈ keep.map Disk.id then
    .error "wrong retirement target"
  else if !s.covered keep then .error "unsafe retirement"
  else .ok { s with revision := revision + 1, copies := keep, phase := .retired target }

def delete (s : State) (revision : Nat) (target : Disk) (readers repairs : Nat) : Except String State :=
  if s.phase ≠ .retired target ∨ s.revision ≠ revision ∨ target.id ∈ s.copies.map Disk.id ∨
      target.host ∈ s.offline then .error "wrong deletion target"
  else if readers ≠ 0 ∨ repairs ≠ 0 then .error "copy still in use"
  else if !s.covered s.copies then .error "unsafe deletion"
  else .ok { s with phase := .done }

/-- A fresh inspection after restart can name the same disk. The host
must give a replacement disk a fresh ID, even at the same address. -/
def decision (s : State) (event : Event) : Except String State := Id.run do
  if s.phase == .done then return .error "event after deletion"

  if s.copies.length < s.required then
    let .member disk := event | return .error "incomplete starting directory"
    if (s.copies.map Disk.id).contains disk.id || (s.copies.map Disk.host).contains disk.host then
      return .error "duplicate disk or host"
    return .ok { s with copies := disk :: s.copies }

  match event with
  | .member _ => return .error "extra member"
  | .inventory report =>
    if report.revision != s.revision then return .error "stale inventory"
    if s.offline.contains report.disk.host then return .error "inventory from offline host"
    if report.bytes != s.bytes then return .error "copy differs from seal"

    -- The new disk can share an address with the old one. It cannot
    -- use an existing copy ID on another host.
    let known := s.copies ++ s.locations
    if known.any (fun disk => disk.id == report.disk.id && disk.host != report.disk.host) then
      return .error "copy changed host"
    return .ok s
  | .down host =>
    if s.offline.contains host then return .error "host already offline"
    return .ok { s with offline := host :: s.offline }
  | .up host =>
    if !s.offline.contains host then return .error "host already online"
    return .ok { s with offline := s.offline.erase host }
  | .publish revision spare => return s.publish revision spare
  | .retire revision target =>
    let .published spare := s.phase | return .error "retirement before publication"
    if spare.id == target.id then return .error "retired the spare"
    return s.retire revision target
  | .delete revision target readers repairs => return s.delete revision target readers repairs

/-- Check each decision against the reports it saw. Only then can the
next round start with an empty inbox. -/
def step (s : State) (event : Event) : Except String State := do
  let next ← s.decision event
  return { next with
    reports := event.reportsAfter s.reports
    locations := event.locationsAfter s.locations }

end State

/-- The header takes line one. A failed step reports the original row
number, including the members that described the starting placement. -/
def replay (s : State) (line : Nat) : List Event → Except (Nat × String) State
  | [] => .ok s
  | event :: rest =>
    match s.step event with
    | .ok next => replay next (line + 1) rest
    | .error reason => .error (line, reason)

end QuorumKit.HistoryChecks.Repair
