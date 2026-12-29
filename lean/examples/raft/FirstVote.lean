import QuorumKit.Raft.Vote

/-!
# Can the front desk vote twice?

All three desks have the same six entries. Try two candidates in term 8,
then let the second try again in term 9. What changes if that candidate
missed the correction to file 1042? See Raft §§5.2 and 5.4.1.
-/

open QuorumKit.Raft

def b : State :=
  { term := 8, votedFor := none, lastLogTerm := 7, lastLogIndex := 6 }

def a : VoteRequest :=
  { term := 8, candidate := 1, lastLogTerm := 7, lastLogIndex := 6 }

def c : VoteRequest := { a with candidate := 3 }

-- Carry the vote into the next call, just as the host must after a restart.
def afterA : State := (step b a).1

#eval (step b a).2
#eval (step afterA c).2
#eval (step afterA { c with term := 9 }).2

example : (step b a).2 = true := by decide
example : (step afterA c).2 = false := by decide
example : (step afterA { c with term := 9 }).2 = true := by decide

example (state : State) (request : VoteRequest)
    (granted : (step state request).2 = true) :
    (step state request).1.votedFor = some request.candidate := by
  exact (step_grant_records_vote state request granted).2

-- Try another election. Both logs agree through entry 6 in term 8.
-- The front desk (B) has Steve at 7. The ferry office (C) still has Dave.
def corrected : State := { afterA with lastLogTerm := 8, lastLogIndex := 7 }
def ferry : VoteRequest := { c with term := 9, lastLogTerm := 8 }

#eval (step corrected ferry).2
example : (step corrected ferry).2 = false := by decide
