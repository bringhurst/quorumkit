import QuorumKit.Raft.Election
import QuorumKit.Raft.Membership

/-!
# What does a leader remember?

A wins with votes from A and B. Later A starts adding D. Which voters
put A in office? Which voters can commit the next entry?

The `leader` case keeps the election and its proof. `leaderMembership`
records a later configuration from the log. See Figure 2 and §6 of the
[Raft paper](https://raft.github.io/raft.pdf).
-/

namespace QuorumKit.Raft

inductive Role where
  | follower
  | candidate (configuration : Configuration) (campaign : Campaign)
  | leader (configuration : Configuration) (campaign : Campaign) (quorum : elected configuration campaign = true)

structure PreCampaign where
  configuration : Configuration
  campaign : Campaign
  round : UInt64

structure ReplicaState where
  hard : State
  role : Role

  -- A pre-vote can disappear on restart. A vote in hard state must survive.
  preCampaign : Option PreCampaign := none
  leaderMembership : Option Membership := none

end QuorumKit.Raft
