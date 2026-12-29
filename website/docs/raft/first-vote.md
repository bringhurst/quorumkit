---
slug: /explanation/first-vote
sidebar_label: 'Lean: Cast a vote'
---

# Your first five minutes in Lean

The Registry has received two applications for the post of leader in
term 8. Both applicants have the same six entries as the front desk.

You're at the front desk, B. The north office, A, asks first. A moment
later the ferry office, C, asks for the same vote. What do you tell C?
What if the ferry tries again in term 9?

## Run the vote

You'll need [Elan](https://github.com/leanprover/elan). From the root
of the checkout, run:

```sh
lake build QuorumKit.Raft.Vote
lake env lean lean/examples/raft/FirstVote.lean
```

Lake builds [the voting rule][vote]. The second command runs
[FirstVote.lean][example] with that rule on Lean's search path.
Predict the first three replies. The fourth belongs to a second run
where the ferry office missed a correction.

```text
true
false
true
false
```

Open `lean/examples/raft/FirstVote.lean`. `import` loads the voting rule.
`open` lets us write `step` for `QuorumKit.Raft.step`.

```lean
import QuorumKit.Raft.Vote

open QuorumKit.Raft

def b : State :=
  { term := 8, votedFor := none, lastLogTerm := 7, lastLogIndex := 6 }

def a : VoteRequest :=
  { term := 8, candidate := 1, lastLogTerm := 7, lastLogIndex := 6 }

def c : VoteRequest := { a with candidate := 3 }
```

Read `def b : State :=` as “give this `State` the name `b`.” B has
six entries. Its last entry came from term 7. It has yet to vote in
term 8. A and C have the same log tip. The `with` expression copies
A's request and changes the candidate number.

## What does B remember?

`step b a` calls `step` with two arguments. It returns a pair.
`.1` selects B's new state and `.2` selects the answer. `#eval` runs
an expression and prints its value.

```lean
-- Carry the vote into the next call, just as the host must after a restart.
def afterA : State := (step b a).1

#eval (step b a).2
#eval (step afterA c).2
#eval (step afterA { c with term := 9 }).2
```

Why pass `afterA` to the second call? Replace it with `b` on the
second `#eval` line. Run `lake env lean lean/examples/raft/FirstVote.lean` again.
C gets a yes in term 8. You've given B its old state back.
That's the crash we'll try in
[the election chapter](./elections.md).

## Make Lean catch a mistake

Restore `afterA`. The next three lines check the original calls. Each
`example` states a claim. `by decide` asks Lean to compute the answer
and check that the claim holds.

```lean
example : (step b a).2 = true := by decide
example : (step afterA c).2 = false := by decide
example : (step afterA { c with term := 9 }).2 = true := by decide
```

Change both copies of `{ c with term := 9 }` to
`{ c with term := 9, lastLogIndex := 5 }`. Run the file again.
The third reply is now `false`. Lean points at the claim that C gets
a yes. Look up `logIsCurrent` in [Vote.lean][vote]. Both logs end in
term 7, so B compares their lengths. Fix the claim and rerun the file.

## Read a proof

What does a yes tell us about B's new state? This example asks
that question for **any** state and request.

```lean
example (state : State) (request : VoteRequest)
    (granted : (step state request).2 = true) :
    (step state request).1.votedFor = some request.candidate := by
  exact (step_grant_records_vote state request granted).2
```

`granted` names the assumption that the answer was yes. Our goal is
to show that B recorded the candidate. `some` means the vote now
holds a candidate number.

`step_grant_records_vote` proves two facts joined by `∧`. The new term
matches the request and the new vote names the candidate. `exact`
finishes the proof with the second fact.

Change the final `.2` to `.1`. Lean shows you the fact you gave it
and the one it needs. Can you change the goal to match the first fact?

## What did the ferry miss?

Start again with the logs from [Dave's complaint](./index.md). Both
copies agree through entry 6 in term 8. The front desk has a seventh
entry, the correction from Dave to Steve. The ferry still lists the
inspector as a goose.

```lean
def corrected : State := { afterA with lastLogTerm := 8, lastLogIndex := 7 }
def ferry : VoteRequest := { c with term := 9, lastLogTerm := 8 }

#eval (step corrected ferry).2
example : (step corrected ferry).2 = false := by decide
```

The fourth reply is `false`. Term 9 gives B a fresh vote. The ferry's
last entry is still one behind, so it can't have that vote.

One last question. When can the front desk send a yes? `step` returns
a value in memory. [Fail the disk write](../explanation/testing-architecture.md#run-three-crash-tests)
to see why the driver waits.

[vote]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Raft/Vote.lean
[example]: https://github.com/bringhurst/quorumkit/blob/master/lean/examples/raft/FirstVote.lean
