import QuorumKit.Vote

namespace QuorumKit.Native

@[export quorumkit_lean_create]
def create (term : UInt64) (hasVote : Bool) (votedFor lastLogTerm lastLogIndex : UInt64) : State :=
  { term, votedFor := if hasVote then some votedFor else none, lastLogTerm, lastLogIndex }

@[export quorumkit_lean_request_vote]
def requestVote (state : State) (term candidate lastLogTerm lastLogIndex : UInt64) : State × Bool :=
  step state { term, candidate, lastLogTerm, lastLogIndex }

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

end QuorumKit.Native
