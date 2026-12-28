import QuorumKit.AtomicCommit.Replicated
import QuorumKit.HistoryChecks.Consensus
import QuorumKit.Paxos.Acceptor
import QuorumKit.Paxos.Learner
import QuorumKit.Paxos.Proposer

/-!
# What does east find on disk?

West answers first. Cut power after it learns the decision. Repeat
with a replicated coordinator and with one Paxos instance per group.
In each instance A and B accept first. B and C handle recovery.
See Gray and Lamport, Consensus on Transaction Commit, §§3.1 and 4.2.
-/

open QuorumKit AtomicCommit

private def transaction : Transaction := ⟨41, [7, 8]⟩
private def voters := Paxos.Configuration.majority [1, 2, 3]

private def requireSome {Value : Type} (where_ : String) : Option Value → IO Value
  | some decision => pure decision
  | none => throw (IO.userError where_)

private def name : Outcome → String
  | .commit => "commit"
  | .abort => "abort"

private def label : Vote → String
  | .prepared => "yes"
  | .rejected => "no"

/-- Record every message and save. Each participant save is one
committed entry in that group's own log. -/
private abbrev Work := StateT (Array String) IO

private def event (line : String) : Work Unit :=
  modify (·.push line)

private def prepare (group : Nat) (requested : Vote) : Work Participant := do
  event s!"send prepare {group}"
  let part := Participant.prepare {} transaction transaction group requested
  let vote ← requireSome "prepare" part.vote
  event s!"save vote {group} {label vote}"
  return part

private def tell (group : Nat) (part : Participant) (out : Outcome) : Work Outcome := do
  event s!"send tell {group} {name out}"
  let answer ← requireSome "tell" (part.tell transaction transaction group out).learned
  event s!"save learned {group} {name answer}"
  return answer

private structure Slot (Value : Type) where
  secondDisk : Paxos.Acceptor Value
  chosen : Value

private def accept {Value : Type} [DecidableEq Value] (showValue : Value → String) (instanceId : Nat)
    (vote : Paxos.Vote Value) (pair : List (Paxos.Peer × Paxos.Acceptor Value)) : Work (Slot Value) := do
  let mut replies := []
  let mut secondDisk := none

  for (peer, disk) in pair do
    event s!"send accept {instanceId} {peer} {vote.ballot} {showValue vote.value}"
    let next ← requireSome "accept" (disk.accept 1 vote)
    let saved ← requireSome "vote" (next.accepted 1)
    event s!"save accepted {instanceId} {peer} {saved.ballot} {showValue saved.value}"
    event s!"send accepted {instanceId} {peer} {saved.ballot} {showValue saved.value}"
    replies := (peer, saved) :: replies

    if peer == 2 then secondDisk := some next

  unless Paxos.learned voters vote replies do throw (IO.userError "missing quorum")
  return ⟨← requireSome "B" secondDisk, vote.value⟩

/-- A fresh instance has one first proposer and three empty disks. -/
private def first {Value : Type} [DecidableEq Value] (showValue : Value → String) (instanceId : Nat)
    (input : Value) : Work (Slot Value) := do
  let slot ← accept showValue instanceId ⟨1, input⟩ [(1, {}), (2, {})]
  if (HistoryChecks.Consensus.check [input] [⟨1, slot.chosen⟩]).isSome then
    throw (IO.userError "unexpected first decision")

  return slot

/-- The new leader starts with B's disk and an unused C. Drop A and
all answers held in memory by the first leader. -/
private def recover {Value : Type} [DecidableEq Value] (showValue : Value → String) (instanceId : Nat)
    (slot : Slot Value) (fresh : Value) : Work Value := do
  let mut promises := []
  let mut pair := []

  for (peer, disk) in [(2, slot.secondDisk), (3, {})] do
    event s!"send prepare2 {instanceId} {peer}"
    let next ← requireSome "promise" (disk.prepare 2)
    event s!"save promise {instanceId} {peer}"
    let prior := ((next.accepted 1).map fun vote => showValue vote.value).getD "empty"
    event s!"send promise {instanceId} {peer} {prior}"
    promises := Paxos.Promise.mk peer 2 (next.accepted 1) :: promises
    pair := (peer, next) :: pair

  let vote ← requireSome "proposal" (Paxos.propose voters 2 promises fresh)
  let recovered := (← accept showValue instanceId vote pair.reverse).chosen

  -- Only the observer has the first announcement. Compare both after recovery.
  let conflict := HistoryChecks.Consensus.check [slot.chosen, vote.value]
    [⟨1, slot.chosen⟩, ⟨2, recovered⟩]
  if conflict.isSome then throw (IO.userError "conflicting decisions")

  return recovered

private def votes (west east : Participant) : Work (List Reply) := do
  let westReply ← requireSome "west" (west.offer transaction 7)
  let eastReply ← requireSome "east" (east.offer transaction 8)
  event s!"send vote 7 {label westReply.vote}"
  event s!"send vote 8 {label eastReply.vote}"
  return [westReply, eastReply]

/-- Return the first answer and the action to run after a crash. -/
private def choose (kind : String) (west east : Participant) : Work (Outcome × Work Outcome) := do
  let showVote := fun reply : Reply => label reply.vote
  let showResult := fun reply : Proposal => name reply.outcome

  match kind with
  | "two" =>
    let disk := transaction.decide none (← votes west east)
    let decision ← requireSome "decision" disk
    event s!"save decision {name decision}"

    return (decision, do
      event "restart coordinator"
      requireSome "reopen" (transaction.decide disk []))
  | "one" =>
    let offer ← requireSome "result" (transaction.propose (← votes west east))
    let slot ← first showResult 0 offer

    return (slot.chosen.outcome, do
      event "restart leader"
      event "send query 7"
      event "send query 8"
      let fresh ← requireSome "retry" (transaction.propose (← votes west east))
      return (← recover showResult 0 slot fresh).outcome)
  | "each" =>
    let westSlot ← first showVote 7 (← requireSome "west" (west.offer transaction 7))
    let eastSlot ← first showVote 8 (← requireSome "east" (east.offer transaction 8))
    let decision ← requireSome "chosen" (transaction.pick [westSlot.chosen, eastSlot.chosen])

    return (decision, do
      event "restart leader"
      let left ← recover showVote 7 westSlot (transaction.fallback 7)
      let right ← recover showVote 8 eastSlot (transaction.fallback 8)
      requireSome "recovered" (transaction.pick [left, right]))
  | _ => throw (IO.userError kind)

private def experiment (kind : String) (requested : Vote) (cut : Bool) : Work Outcome := do
  let west ← prepare 7 requested
  let east ← prepare 8 .prepared
  let (out, restart) ← choose kind west east

  let _ ← tell 7 west out
  if cut then
    event "crash"
    let ready ← requireSome "east vote" east.vote
    event s!"east {label ready} {((east.learned.map name).getD "waiting")}"
    tell 8 east (← restart)
  else
    tell 8 east out

def main (args : List String) : IO Unit := do
  for cut in [false, true] do
    for requested in [Vote.prepared, .rejected] do
      for kind in ["two", "one", "each"] do
        let (answer, trace) ← (experiment kind requested cut).run #[]
        let title := s!"{kind} {label requested} {if cut then "crash" else "live"}"

        if args == ["--trace"] then
          IO.println s!"start {title}"
          for entry in trace do IO.println entry
        else
          let saves := trace.countP (·.startsWith "save ")
          let messages := trace.countP (·.startsWith "send ")
          IO.println s!"{title}: {name answer}, {saves} saves, {messages} messages"
