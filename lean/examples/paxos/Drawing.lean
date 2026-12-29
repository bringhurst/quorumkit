import QuorumKit.Paxos

/-!
# Can Bob take the last inspection berth on the ferry?

Four desks must promise and two must accept. The north office and the
front desk both save Alice. The lights go out at the north office.
The ferry office draws Bob. Which reply decides who gets the berth?
See Howard, Malkhi and Spiegelman, *Flexible Paxos*, §3.
-/

open QuorumKit.Paxos

def drawing : Configuration := ⟨[1, 2, 3, 4, 5], 4, 2⟩

def takeover : Option (Vote String) := do
  let empty : Acceptor String := {}
  let saved ← empty.accept 1 ⟨1, "Alice"⟩

  -- Only the front desk (2) can still report the first ballot. Its disk survives a restart.
  let b ← saved.prepare 2
  let others ← empty.prepare 2

  -- Give each desk one row. Three empty answers cannot outvote a single saved vote.
  let replies := [2, 3, 4, 5].map fun id =>
    Promise.mk id 2 (if id == 2 then b.accepted 1 else others.accepted 1)
  propose drawing 2 replies "Bob"

#eval takeover
example : takeover = some ⟨2, "Alice"⟩ := by decide
