import QuorumKit.Paxos.Fast

/-!
# A voted Steve and B voted Shirley. Ask C.

D and E are missing. Could they have completed the sale? Change the
winning count, then change C's report. Predict which name can win.
-/

open QuorumKit.Paxos QuorumKit.Paxos.Fast

private def drawing (needed : Nat) (third : Option String) : IO Unit := do
  let rules : Quorums := ⟨Configuration.majority [0, 1, 2, 3, 4], needed⟩
  let answer := fun (p : Peer) =>
    if p == 0 then some "Steve" else if p == 1 then some "Shirley" else third
  let report := fun p => (answer p).map (Vote.mk 1)
  let possible := fun name => rules.possible [0, 1, 2] report ⟨1, name⟩
  let steve := possible "Steve"
  let shirley := possible "Shirley"

  IO.println s!"Need {needed}, C: {third.getD "no vote"}, valid={rules.valid}, Steve={steve}, Shirley={shirley}"

def main : IO Unit := do
  drawing 3 none
  drawing 4 none
  drawing 4 (some "Steve")
