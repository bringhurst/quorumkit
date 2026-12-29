/-!
# Can the coordinator clear both names for a vote?

A and B have promised to sit out earlier ballots. Neither has voted.
The coordinator can clear Steve and Shirley. How many instructions to vote
can it send? Follow the two names from 1c to 2a in Lamport,
*Byzantizing Paxos by Refinement*, §§2.2 and 4, corrected 2012.

PCon is the intermediate protocol. Every voter here follows the rules.
The history keeps each send so a message can arrive late or repeatedly.
There is one drawing, one fixed group and no clock.
-/

namespace QuorumKit.BPCon.History.PCon

abbrev Peer := Nat
abbrev Ballot := Nat

/-- Each quorum lists real acceptors. In particular, a quorum must
meet itself. The list order and repeated names give no extra votes. -/
structure Group where
  quorum : List Peer → Prop
  meet : ∀ a b, quorum a → quorum b → ∃ p ∈ a, p ∈ b

inductive Message (α : Type) where
  | ask (b : Ballot)                         -- 1a
  | promise (p : Peer) (b : Ballot)          -- 1b
  | permit (b : Ballot) (name : α)           -- 1c
  | issue (b : Ballot) (name : α)            -- 2a
  | vote (p : Peer) (b : Ballot) (name : α)  -- 2b
  deriving DecidableEq, Repr

abbrev Sends (α : Type) := List (Message α)

variable {α : Type}

/-- A promise freezes the votes below its ballot. Read the earlier
votes from the history. A real 1b needs only the latest of them.
P3c can cite a permission even if nobody voted in its ballot. -/
inductive Reason (sent : Sends α) (peers : List Peer) (b : Ballot) (name : α) : Prop where
  | empty (none : ∀ p ∈ peers, ∀ d < b, ∀ x, Message.vote p d x ∉ sent) :
      Reason sent peers b name
  | earlier (c : Ballot) (lower : c < b) (permit : Message.permit c name ∈ sent)
      (limit : ∀ p ∈ peers, ∀ d < b, ∀ x, Message.vote p d x ∈ sent → d < c ∨ (d = c ∧ x = name)) :
      Reason sent peers b name

/-- Add one send. Check the applicant's proposal before clearing a name.
Only 2a spends the leader's one instruction for this ballot. -/
inductive Enabled (group : Group) (input : α → Prop) (sent : Sends α) : Message α → Prop where
  | ask (b : Ballot) : Enabled group input sent (.ask b)
  | promise (p : Peer) (b : Ballot) (asked : Message.ask b ∈ sent)
      (fresh : ∀ d, Message.promise p d ∈ sent → d < b)
      (later : ∀ d x, Message.vote p d x ∈ sent → d < b) :
      Enabled group input sent (.promise p b)
  | permit (b : Ballot) (name : α) (applicant : input name) (peers : List Peer)
      (enough : group.quorum peers) (answers : ∀ p ∈ peers, Message.promise p b ∈ sent)
      (reason : Reason sent peers b name) : Enabled group input sent (.permit b name)
  | issue (b : Ballot) (name : α) (cleared : Message.permit b name ∈ sent)
      (unused : ∀ x, Message.issue b x ∉ sent) : Enabled group input sent (.issue b name)
  | vote (p : Peer) (b : Ballot) (name : α) (issued : Message.issue b name ∈ sent)
      (openBallot : ∀ d, Message.promise p d ∈ sent → d ≤ b)
      (later : ∀ d x, Message.vote p d x ∈ sent → d < b) :
      Enabled group input sent (.vote p b name)

inductive Run (group : Group) (input : α → Prop) : Sends α → Prop where
  | start : Run group input []
  | send {sent m} (prior : Run group input sent) (step : Enabled group input sent m) :
      Run group input (m :: sent)

/-- The votes can settle the drawing even if every learner misses them. -/
def Chosen (group : Group) (sent : Sends α) (b : Ballot) (name : α) : Prop :=
  ∃ peers, group.quorum peers ∧ ∀ p ∈ peers, Message.vote p b name ∈ sent

end QuorumKit.BPCon.History.PCon
