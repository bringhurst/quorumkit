import QuorumKit.Paxos.Checkpoint
import QuorumKit.Paxos.Journal.Cursor

/-!
# How much of the till changed when B promised ballot four?

B has a checkpoint through slot one and eight later votes. Save just
the new ballot. Now replay that promise and a vote in slot ten. Which
votes survive if B then installs a checkpoint through slot nine?

Each batch is a list of changes in save order. The store gives recovery
a complete prefix of batches. See Lamport, *Paxos Made Simple*,
§§2.2 and 2.5 on what must reach stable storage before a reply.
-/

namespace QuorumKit.Paxos.Journal

/-- Use `Entry` as the value type for a log with holes and read markers. -/
inductive Change (α σ : Type) where
  | promise (ballot : Ballot)
  | vote (slot : Slot) (value : Vote α)
  | install (copy : Checkpoint σ)
  deriving DecidableEq, Repr

/-- B can answer a retry from an earlier save. Every new vote needs
one record before the reply can leave. -/
inductive Action where
  | refuse
  | reply
  | save
  deriving DecidableEq, Repr

/-- The host compares the entries, including the tag and marker origin.
Use the same 65,536-slot window after every checkpoint. -/
def checkVote (cut s : Slot) (promised previous ballot : Ballot) (sameEntry : Bool) : Action :=
  if s > cut + 65536 ∨ s ≥ 2^63 ∨ previous > promised then .refuse
  else
    let sameVote := decide (previous = ballot) && sameEntry
    if cut < s ∧ canAccept promised previous ballot sameVote then
      if promised = ballot ∧ sameVote then .reply else .save
    else .refuse

variable {α σ : Type} [DecidableEq α]

def start (initial : σ) : Compact α σ := ⟨⟨0, initial⟩, {}⟩

/-- Call after `Compact.accept` succeeds. The earlier save already
covers the reply to a repeated accept at the same promise. -/
def vote (disk : Compact α σ) (s : Slot) (v : Vote α) : List (Change α σ) :=
  if disk.suffix.promised = v.ballot ∧ disk.suffix.accepted s = some v then []
  else [.vote s v]

/-- A vote raises the promise too. Install against the disk reached
here, including votes saved while the checkpoint was in flight. -/
def apply (disk : Compact α σ) : Change α σ → Option (Compact α σ)
  | .promise b => disk.prepare b
  | .vote s v => disk.accept s v
  | .install copy => some (disk.install copy)

def replay (base : Compact α σ) (changes : List (Change α σ)) : Option (Compact α σ) :=
  changes.foldlM apply base

/-- Restore the base, then apply each complete batch in publication order. -/
def recover (base : Compact α σ) (batches : List (List (Change α σ))) : Option (Compact α σ) :=
  batches.foldlM replay base

end QuorumKit.Paxos.Journal
