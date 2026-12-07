import QuorumKit.Election
import QuorumKit.Follower

namespace QuorumKit

inductive Role where
  | follower
  | candidate (configuration : Configuration) (campaign : Campaign)
  | leader (configuration : Configuration) (campaign : Campaign) (quorum : elected configuration campaign = true)

structure ReplicaState where
  hard : State
  role : Role

private def validVoters (voters : List UInt64) : Bool :=
  decide (voters ≠ [] ∧ voters.Nodup)

def validConfiguration : Configuration → Bool
  | .stable voters => validVoters voters
  | .joint oldVoters newVoters => validVoters oldVoters && validVoters newVoters

private def campaignRole (configuration : Configuration) (campaign : Campaign) : Role :=
  if won : elected configuration campaign = true then
    .leader configuration campaign won
  else
    .candidate configuration campaign

/-- Start a campaign after the host's election timeout and pre-vote checks.
The host writes the new hard state before sending requests or acting as leader. -/
def beginCampaign (state : ReplicaState) (configuration : Configuration) (self maxTerm : UInt64) :
    Option ReplicaState :=
  match state.role with
  | .leader .. => none
  | _ =>
    if validConfiguration configuration then
      (startElection state.hard configuration self maxTerm).map fun (hard, campaign) =>
        { hard, role := campaignRole configuration campaign }
    else
      none

/-- Count only replies for the active campaign from its voters. A higher term
in such a reply ends the campaign and clears the vote. -/
def receiveVoteReply (state : ReplicaState) (reply : VoteReply) : ReplicaState :=
  match state.role with
  | .candidate configuration campaign =>
    if reply.requestTerm = campaign.term ∧ isVoter configuration reply.peer = true then
      if state.hard.term < reply.term then
        { hard := { state.hard with term := reply.term, votedFor := none }, role := .follower }
      else
        { state with role := campaignRole configuration (recordGrant configuration campaign reply) }
    else
      state
  | _ => state

def receiveVote (state : ReplicaState) (request : VoteRequest) : ReplicaState × Bool :=
  let (hard, granted) := step state.hard request
  let role := if state.hard.term < hard.term then Role.follower else state.role
  ({ hard, role }, granted)

def receiveAppend (state : ReplicaState) (term : UInt64) (log : LogView UInt64)
    (request : AppendRequest UInt64) : ReplicaState × Option AppendEdit :=
  let (hard, edit) := stepAppend state.hard term log request
  let role := if term < state.hard.term then state.role else Role.follower
  ({ hard, role }, edit)

theorem receiveVoteReply_term_monotone (state : ReplicaState) (reply : VoteReply) :
    state.hard.term ≤ (receiveVoteReply state reply).hard.term := by
  cases role : state.role with
  | follower => simp [receiveVoteReply, role]
  | leader _ _ _ => simp [receiveVoteReply, role]
  | candidate configuration campaign =>
    by_cases active : reply.requestTerm = campaign.term ∧ isVoter configuration reply.peer = true
    · by_cases later : state.hard.term < reply.term
      · simpa [receiveVoteReply, role, active, later] using UInt64.le_of_lt later
      · simp [receiveVoteReply, role, active, later]
    · simp [receiveVoteReply, role, active]

theorem receiveAppend_follows (state : ReplicaState) (term : UInt64) (log : LogView UInt64)
    (request : AppendRequest UInt64) (current : state.hard.term ≤ term) :
    (receiveAppend state term log request).1.role = .follower := by
  simp [receiveAppend, UInt64.not_lt.mpr current]

end QuorumKit
