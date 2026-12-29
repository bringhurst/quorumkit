import QuorumKit.Paxos.History.Fast

/-!
# Which vote can D and E hide?

Try every ordered pair of fast quorums on five voters. For each pair
ask every possible prepare quorum who voted in both. Include the case
where the two lists are identical.
-/

namespace FastTests

open QuorumKit.Paxos QuorumKit.Paxos.Fast

private def members (mask : Nat) : List Nat := (List.range 5).filter mask.testBit
private def sets (n : Nat) := (List.range 32).filter fun mask => (members mask).length == n

private def misses (prepare fast : Nat) : Nat := Id.run do
  let mut missed := 0
  for p in sets prepare do
    for x in sets fast do
      for y in sets fast do
        if (members p).all (fun id => !(x.testBit id && y.testBit id)) then
          missed := missed + 1
  return missed

#guard (sets 3).length == 10 && (sets 4).length == 5
#guard misses 3 3 == 180
#guard misses 3 4 == 0

-- ABC versus ADE and BDE. Each pair meets. Nobody is on all three lists.
example : members 7 = [0, 1, 2] := by decide
example : members 25 = [0, 3, 4] := by decide
example : members 26 = [1, 3, 4] := by decide
example : 7 &&& 25 &&& 26 = (0 : Nat) := by decide

private def policy (prepare classic fast : Nat) : Quorums :=
  ⟨⟨[0, 1, 2, 3, 4], prepare, classic⟩, fast⟩

-- Check both inequalities against enumeration, including one vote
-- too few in either phase. Outsiders cannot fill a missing position.
private def crosses (prepare classic : Nat) : Bool :=
  (sets prepare).all fun p => (sets classic).all fun c => (members p).any c.testBit

#guard (List.range 6).all fun p => (List.range 6).all fun f =>
  (List.range 6).all fun c => (policy p c f).valid == (crosses p c && misses p f == 0)

example : (policy 3 3 6).valid = false := by decide
example : (policy 5 1 3).valid = true := by decide
example : (Quorums.mk ⟨[0, 0, 1], 2, 2⟩ 3).valid = false := by decide
example : (policy 3 3 4).classic.count [0, 0, 1, 9] = 2 := by decide

private def steve : Vote String := ⟨1, "Steve"⟩
private def shirley : Vote String := ⟨1, "Shirley"⟩
private def split (peer : Peer) : Option (Vote String) :=
  if peer == 0 then some steve else if peer == 1 then some shirley else none

-- Give every missing vote to each applicant in turn. Three votes let
-- both pass. Four votes rule out both. A reply is different from silence.
example : (policy 3 3 3).possible [0, 1, 2] split steve = true := by decide
example : (policy 3 3 3).possible [0, 1, 2] split shirley = true := by decide
example : (policy 3 3 4).possible [0, 1, 2] split steve = false := by decide
example : (policy 3 3 4).possible [0, 1, 2] split shirley = false := by decide

private def withC (peer : Peer) := if peer == 2 then some steve else split peer
example : (policy 3 3 4).possible [0, 1, 2] withC steve = true := by decide
example : (policy 3 3 4).possible [0, 1, 2] withC ⟨2, "Steve"⟩ = false := by decide

example {other : Vote String} (possible : (policy 3 3 4).possible [0, 1, 2] withC other = true) :
    other = steve :=
  History.Fast.unique (by decide) (by decide) possible (by decide)

private def rules := policy 3 3 4
private def a : Promise String := ⟨0, 2, some steve⟩
private def b : Promise String := ⟨1, 2, some shirley⟩
private def c : Promise String := ⟨2, 2, none⟩

-- A split at the highest round can leave a free choice. If C voted,
-- put the dissenting vote first and last. Recovery must agree.
example : rules.recover 2 [a, b, c] = some .free := by decide
example : rules.recover 2 [b, a, { c with accepted := some steve }] = some (.only "Steve") := by decide
example : rules.recover 2 [a, { c with accepted := some steve }, b] = some (.only "Steve") := by decide
example : rules.recover 2 [b, a, { c with accepted := some shirley }] = some (.only "Shirley") := by decide

-- A unanimous high vote wins even when it cannot fill a fast quorum.
example : rules.recover 2 [a, { b with accepted := none }, c] = some (.only "Steve") := by decide
example : rules.recover 2 [c, ⟨3, 2, none⟩, ⟨4, 2, none⟩] = some .free := by decide

-- A classic vote can carry the name above an earlier collision.
private def laterA : Promise String := ⟨0, 3, some steve⟩
private def laterB : Promise String := ⟨1, 3, some shirley⟩
private def recovered : Promise String := ⟨2, 3, some ⟨2, "Gale"⟩⟩
example : rules.recover 3 [laterA, laterB, recovered] = some (.only "Gale") := by decide
example : rules.recover 3 [⟨0, 3, some ⟨2, "Glen"⟩⟩, laterB, recovered] = none := by decide

example : rules.recover 2 [a, b] = none := by decide
example : rules.recover 2 [a, b, c, c] = none := by decide
example : rules.recover 2 [a, b, c, ⟨5, 2, none⟩] = none := by decide
example : rules.recover 2 [a, b, c, ⟨3, 1, none⟩] = none := by decide
example : rules.recover 2 [a, b, ⟨2, 2, some ⟨0, "Gale"⟩⟩] = none := by decide
example : rules.recover 2 [a, b, ⟨2, 2, some ⟨2, "Gale"⟩⟩] = none := by decide
example : (policy 3 3 3).recover 2 [a, b, c] = none := by decide

-- A delayed acknowledgment from another round cannot complete the decision.
private def voters (v : Vote String) : List (Peer × Vote String) := [(0, v), (1, v), (2, v)]
example : rules.learned steve ((3, steve) :: voters steve) = true := by decide
example : rules.learned steve ((3, shirley) :: voters steve) = false := by decide
example : rules.learned steve ((3, ⟨2, "Steve"⟩) :: voters steve) = false := by decide
example : rules.learned steve ((2, steve) :: voters steve) = false := by decide
example : rules.learned steve ((5, steve) :: voters steve) = false := by decide
example : rules.learned ⟨2, "Steve"⟩ (voters ⟨2, "Steve"⟩) = true := by decide

end FastTests
