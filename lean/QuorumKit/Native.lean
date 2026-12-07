import QuorumKit.Follower

namespace QuorumKit.Native

@[export quorumkit_lean_create]
def create (term : UInt64) (hasVote : Bool) (votedFor lastLogTerm lastLogIndex : UInt64) : State :=
  { term, votedFor := if hasVote then some votedFor else none, lastLogTerm, lastLogIndex }

@[export quorumkit_lean_request_vote]
def requestVote (state : State) (term candidate lastLogTerm lastLogIndex : UInt64) : State × Bool :=
  step state { term, candidate, lastLogTerm, lastLogIndex }

@[export quorumkit_lean_pre_vote]
def checkPreVote (state : State) (term lastLogTerm lastLogIndex : UInt64) : Bool :=
  preVote state { term, candidate := 0, lastLogTerm, lastLogIndex }

@[export quorumkit_lean_result_state]
def resultState (result : State × Bool) : State := result.1

@[export quorumkit_lean_result_granted]
def resultGranted (result : State × Bool) : Bool := result.2

@[export quorumkit_lean_state_term]
def stateTerm (state : State) : UInt64 := state.term

@[export quorumkit_lean_state_has_vote]
def stateHasVote (state : State) : Bool := state.votedFor.isSome

@[export quorumkit_lean_state_voted_for]
def stateVotedFor (state : State) : UInt64 := state.votedFor.getD 0

@[export quorumkit_lean_state_last_term]
def stateLastTerm (state : State) : UInt64 := state.lastLogTerm

@[export quorumkit_lean_state_last_index]
def stateLastIndex (state : State) : UInt64 := state.lastLogIndex

@[export quorumkit_lean_append]
def append (state : State) (term baseTerm baseIndex committed prevTerm prevIndex leaderCommit : UInt64)
    (localTerms incomingTerms : Array UInt64) : State × Option AppendEdit :=
  stepAppend state term
    { baseIndex := baseIndex.toNat, baseTerm, entries := localTerms.toList, committed := committed.toNat }
    { prevIndex := prevIndex.toNat, prevTerm, entries := incomingTerms.toList, leaderCommit := leaderCommit.toNat }

@[export quorumkit_lean_append_state]
def appendState (result : State × Option AppendEdit) : State := result.1

@[export quorumkit_lean_append_accepted]
def appendAccepted (result : State × Option AppendEdit) : Bool := result.2.isSome

@[export quorumkit_lean_append_keep]
def appendKeep (result : State × Option AppendEdit) : UInt64 :=
  (result.2.map fun edit => UInt64.ofNat edit.log.keep).getD 0

@[export quorumkit_lean_append_skip]
def appendSkip (result : State × Option AppendEdit) : UInt64 :=
  (result.2.map fun edit => UInt64.ofNat edit.log.skip).getD 0

@[export quorumkit_lean_append_committed]
def appendCommitted (result : State × Option AppendEdit) : UInt64 :=
  (result.2.map fun edit => UInt64.ofNat edit.committed).getD 0

end QuorumKit.Native
