import QuorumKit.Paxos.History

/-!
# Can A recover a choice after the last voter erases it?

All five desks save Alice's fee at ballot one. B promises ballot six
just before its checkpoint. Every other promise comes after publication.
Predict which reply still carries the vote. Repeat for each quorum rule.
-/

namespace HistoryTests.Compaction
open QuorumKit.Paxos QuorumKit.Paxos.History QuorumKit.Paxos.History.Compaction

private inductive Profile where
  | three
  | four
  | five

private def peers : List Peer := [0, 1, 2, 3, 4]
private def group (profile : Profile) : Configuration :=
  let n := match profile with
    | .three => 3
    | .four => 4
    | .five => 5
  ⟨peers, n, 6 - n⟩

private def receipt (applicants : List String) (applicant : String) := applicants ++ [applicant]
private def paid : Checkpoint (List String) := ⟨1, ["Alice"]⟩
private def alice : Vote String := ⟨1, "Alice"⟩
private abbrev Desks := Cluster String (List String)

variable (profile : Profile)

private abbrev Legal := Run (group profile) receipt []

private def prepare (cluster : Desks) (p : Peer) (b : Ballot) :=
  let disk := cluster.disk p
  cluster.promise (group profile) p b ((disk.prepare b).getD disk)

private def save (cluster : Desks) (p : Peer) :=
  let disk := cluster.disk p
  cluster.vote p 1 alice ((disk.accept 1 alice).getD disk)

private def replies (cluster : Desks) : Replies String :=
  (peers.take (group profile).prepareCount).map fun peer => (peer, (cluster.history.logs peer).disk)

private def opened := prepare profile (.start []) 0 1
private def ab := prepare profile (opened profile) 1 1
private def abc := prepare profile (ab profile) 2 1
private def abcd := prepare profile (abc profile) 3 1
private def ready := prepare profile (abcd profile) 4 1
private def first := replies profile (.start [])
private def leader := (ready profile).enter 0 (.leading 1 (first profile))

private theorem prepared : Legal profile (leader profile) := by
  have start : Legal profile (.start []) := .start (by cases profile <;> decide)
  have a : Legal profile (opened profile) := .step start
    (.promise 0 1 _ (by simp [group, peers]) (.inl rfl) rfl)
  have b : Legal profile (ab profile) := .step a
    (.promise 1 1 _ (by simp [group, peers]) (.inr ⟨{}, List.mem_cons_self⟩) rfl)
  have c : Legal profile (abc profile) := .step b
    (.promise 2 1 _ (by simp [group, peers]) (.inr ⟨{}, List.mem_cons_self⟩) rfl)
  have d : Legal profile (abcd profile) := .step c
    (.promise 3 1 _ (by simp [group, peers]) (.inr ⟨{}, List.mem_cons_self⟩) rfl)
  have e : Legal profile (ready profile) := .step d
    (.promise 4 1 _ (by simp [group, peers]) (.inr ⟨{}, List.mem_cons_self⟩) rfl)

  refine .step e (.freeze 1 (first profile) rfl (by cases profile <;> decide)
    (by cases profile <;> rfl) (by cases profile <;> decide) ?_)
  intro row member
  obtain ⟨peer, found, rfl⟩ := List.mem_map.mp member
  have eligible := List.mem_of_mem_take found
  simp [peers] at eligible
  rcases eligible with rfl | rfl | rfl | rfl | rfl <;> exact List.mem_cons_self

private def a := save (leader profile) 0
private def b := save (a profile) 1
private def c := save (b profile) 2
private def d := save (c profile) 3
private def allVoted := save (d profile) 4

private theorem voted : Legal profile (allVoted profile) := by
  have one : Legal profile (a profile) := .step (prepared profile)
    (.issue 1 alice _ (first profile) "Alice" rfl (by cases profile <;> rfl) rfl)
  have two : Legal profile (b profile) := .step one
    (.accept 1 1 alice _ (by simp [group, peers]) List.mem_cons_self rfl)
  have three : Legal profile (c profile) := .step two
    (.accept 2 1 alice _ (by simp [group, peers]) List.mem_cons_self rfl)
  have four : Legal profile (d profile) := .step three
    (.accept 3 1 alice _ (by simp [group, peers]) List.mem_cons_self rfl)
  exact .step four (.accept 4 1 alice _ (by simp [group, peers]) List.mem_cons_self rfl)

private theorem printed : Delivery (group profile) (allVoted profile).history [(1, alice)] ["Alice"] := by
  have heard : Delivery (group profile) (allVoted profile).history [(1, alice)] [] := by
    refine .hear .empty (peers.map (·, alice)) ?_ (by cases profile <;> decide)
    intro r member
    simp [peers] at member
    rcases member with rfl | rfl | rfl | rfl | rfl <;> exact List.mem_cons_self
  exact .print (v := alice) heard List.mem_cons_self

-- B keeps its vote long enough to answer A. The other four cut first.
private def waiting := ((((allVoted profile).install 0 paid).install 2 paid).install 3 paid).install 4 paid
private def ask := prepare profile (waiting profile) 0 6
private def reply := prepare profile (ask profile) 1 6
private def restarted := ((reply profile).install 1 paid).enter 1 .idle

private theorem delayed : Legal profile (restarted profile) := by
  have copy : Published (group profile) (allVoted profile).history receipt [] paid := ⟨_, _, printed profile, rfl⟩
  have firstCut := Run.step (voted profile) (.install 0 paid copy)
  have thirdCut := Run.step firstCut (.install 2 paid copy)
  have fourthCut := Run.step thirdCut (.install 3 paid copy)
  have cut : Legal profile (waiting profile) := .step fourthCut (.install 4 paid copy)

  have start : Event (group profile) receipt [] (waiting profile) (ask profile) :=
    .promise 0 6 _ (by simp [group, peers]) (.inl (by cases profile <;> decide)) rfl
  have answer : Event (group profile) receipt [] (ask profile) (reply profile) :=
    .promise 1 6 _ (by simp [group, peers]) (.inr (by cases profile <;> exact ⟨_, List.mem_cons_self⟩)) rfl
  have ready := Run.step (Run.step cut start) answer
  have heard := answer.keep (start.keep (printed profile))
  have saved := Run.step ready (.install 1 paid ⟨_, _, heard, rfl⟩)
  exact .step saved (.restart 1)

private def third := prepare profile (restarted profile) 2 6
private def fourth := prepare profile (third profile) 3 6
private def fifth := prepare profile (fourth profile) 4 6
private def second := replies profile (allVoted profile)
private def takeover := (fifth profile).enter (State.owner (group profile) 6) (.leading 6 (second profile))

private theorem recovered : Legal profile (takeover profile) := by
  have three : Legal profile (third profile) := .step (delayed profile)
    (.promise 2 6 _ (by simp [group, peers]) (.inr (by cases profile <;> exact ⟨_, List.mem_cons_self⟩)) rfl)
  have four : Legal profile (fourth profile) := .step three
    (.promise 3 6 _ (by simp [group, peers]) (.inr (by cases profile <;> exact ⟨_, List.mem_cons_self⟩)) rfl)
  have five : Legal profile (fifth profile) := .step four
    (.promise 4 6 _ (by simp [group, peers]) (.inr (by cases profile <;> exact ⟨_, List.mem_cons_self⟩)) rfl)

  refine .step five (.freeze 6 (second profile) ?_ ?_ ?_ ?_ ?_)
  · cases profile <;> rfl
  · cases profile <;> decide
  · cases profile <;> rfl
  · cases profile <;> decide
  intro row member
  obtain ⟨peer, found, rfl⟩ := List.mem_map.mp member
  have eligible := List.mem_of_mem_take found
  simp [peers] at eligible
  rcases eligible with rfl | rfl | rfl | rfl | rfl <;> exact List.mem_cons_self

private def frozen := offers (second profile) ((takeover profile).sent 6) 6

example : (frozen profile).filterMap (fun row => row.suffix.accepted 1) = [alice] := by
  cases profile <;> rfl

example : peers.map (fun p => ((takeover profile).disk p).suffix.accepted 1) =
    [none, none, none, none, none] := rfl

example : ((takeover profile).disk 0).select (group profile) 6 (frozen profile) 1 "Bob" = none := by
  cases profile <;> rfl

-- The history still justifies Alice's receipt. Bob can take slot two.
private def bob : Vote String := ⟨6, "Bob"⟩
private def next := (takeover profile).vote 0 2 bob
  ((((takeover profile).disk 0).accept 2 bob).getD ((takeover profile).disk 0))

private theorem issued : Legal profile (next profile) := by
  have ready := recovered profile
  cases profile <;> exact .step ready (.issue 2 bob _ (second _) "Bob" rfl rfl rfl)

-- Rotate A's journal just before the checkpoint. Three changes recover
-- the whole suffix. B's journal contains no vote for Bob yet.
example : Journal.recover ((allVoted profile).disk 0) [[.install paid], [.promise 6, .vote 2 bob]] =
    some ((next profile).disk 0) := by
  exact (voted profile).resume (issued profile) _ rfl

example : Journal.recover ((allVoted profile).disk 1) [[.promise 6], [.install paid]] =
    some ((next profile).disk 1) := by
  exact (voted profile).resume (issued profile) _ rfl

example : (issued profile).refines.reached.execution.Applied ["Alice"] := by
  obtain ⟨known, applicants, delivery, equal⟩ := (issued profile).refines.current 0
  change paid = _ at equal
  have same : applicants = ["Alice"] := by
    have fold : ∀ xs ys : List String, xs.foldl receipt ys = ys ++ xs := by
      intro xs
      induction xs with
      | nil => simp
      | cons x xs ih => simp [ih, receipt]
    simpa [paid, fold] using (congrArg Checkpoint.state equal).symm
  subst applicants
  exact (delivery.sound (issued profile).refines.reached).2

end HistoryTests.Compaction
