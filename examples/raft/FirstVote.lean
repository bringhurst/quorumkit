import QuorumKit.Raft.Vote

open QuorumKit.Raft

def b : State :=
  { term := 8, votedFor := none, lastLogTerm := 7, lastLogIndex := 6 }

def a : VoteRequest :=
  { term := 8, candidate := 1, lastLogTerm := 7, lastLogIndex := 6 }

def c : VoteRequest := { a with candidate := 3 }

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
