/-!
# Should east give up on a silent coordinator?

West and east reserve their rows. The coordinator saves commit and
tells west. Its machine stops. East has only its own prepare on disk.
It must wait for evidence of the decision.

See Gray and Lamport, Consensus on Transaction Commit, §3.1 and Fig. 2.
Use one ID and participant list for the whole transaction. The host
checks the sender and finishes each save before sending the reply.
A crash can lose any inbox. The saved votes and decisions survive.
-/

namespace QuorumKit.AtomicCommit

structure Transaction where
  id : Nat
  groups : List Nat
  deriving DecidableEq, Repr

def Transaction.valid (transaction : Transaction) : Bool :=
  decide (transaction.groups ≠ [] ∧ transaction.groups.Nodup)

inductive Vote where
  | prepared
  | rejected
  deriving DecidableEq, Repr

inductive Outcome where
  | commit
  | abort
  deriving DecidableEq, Repr

structure Reply where
  transaction : Transaction
  group : Nat
  vote : Vote
  deriving DecidableEq, Repr

/-- A prepared group holds its reservation until it learns the decision. -/
structure Participant where
  vote : Option Vote := none
  learned : Option Outcome := none
  deriving DecidableEq, Repr

/-- Save once. On retry the host can resend the recorded vote. -/
def Participant.prepare (localState : Participant) (transaction request : Transaction) (group : Nat)
    (vote : Vote) : Participant :=
  if request = transaction ∧ transaction.valid ∧ group ∈ transaction.groups ∧
      localState.vote = none ∧ localState.learned = none then
    { localState with vote := some vote }
  else localState

/-- A rejection can end the transaction before the last group prepares. -/
def Participant.tell (localState : Participant) (transaction request : Transaction) (group : Nat)
    (result : Outcome) : Participant :=
  if request = transaction ∧ transaction.valid ∧ group ∈ transaction.groups ∧ localState.learned = none ∧
      (result = .abort ∨ localState.vote = some .prepared) then
    { localState with learned := some result }
  else localState

/-- Count groups by name. A duplicate cannot fill a missing reservation. -/
def Transaction.pick (transaction : Transaction) (inbox : List Reply) : Option Outcome :=
  if transaction.valid then
    if transaction.groups.any fun group => inbox.contains ⟨transaction, group, .rejected⟩ then some .abort
    else if transaction.groups.all fun group => inbox.contains ⟨transaction, group, .prepared⟩ then some .commit
    else none
  else none

/-- The coordinator sends only the answer it saved here. On restart
read this slot before asking for missing votes. -/
def Transaction.decide (transaction : Transaction) (saved : Option Outcome) (inbox : List Reply) :
    Option Outcome := saved.or (transaction.pick inbox)

end QuorumKit.AtomicCommit
