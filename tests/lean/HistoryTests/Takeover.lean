import QuorumKit.HistoryChecks.Consensus
import QuorumKit.Paxos.History

/-!
# Can the new leader tell an empty command from a hole?

Follow `HoleBeforeAChosenSlot` in tests/cpp/paxos/driver_smoke.cpp.
A proposes Shirley in slot one and the empty string in slot two.
B sees only slot two. C prepares with B. Which slot needs a no-op?
Start with Dave on file. Which name goes on the receipt for slot two?
-/

namespace HistoryTests.Takeover
open QuorumKit.Paxos QuorumKit.Paxos.History

private abbrev Command := Option String
private abbrev Cluster := State Command
private def group := Configuration.majority [0, 1, 2]
private def start : Cluster := {}

-- Each constructor below checks the actual successful transition. A
-- fallback image on a failed request cannot satisfy its save premise.
private def prepare (state : Cluster) (peer : Peer) (b : Ballot) : Cluster :=
  let disk := (state.logs peer).disk
  state.promise group peer b ((disk.prepare b).getD disk)

private def accept (state : Cluster) (peer : Peer) (s : Slot) (v : Vote Command) : Cluster :=
  let disk := (state.logs peer).disk
  state.vote peer s v ((disk.accept s v).getD disk)

private def a := prepare start 0 1
private def b := prepare a 1 1
private def first : Replies Command := [(0, {}), (1, {})]
private def leader := b.enter 0 (.leading 1 first)
private def lost : Vote Command := ⟨1, some "Shirley"⟩
private def clearName : Vote Command := ⟨1, some ""⟩
private def one := accept leader 0 1 lost
private def two := accept one 0 2 clearName
private def bothVoted := accept two 1 2 clearName

private theorem ready : Reached group leader := by
  have valid : (Native.group 3 2 2).valid = true := by
    rw [valid_group]
    decide

  have init : Reached group start := .start valid
  have opened : Reached group a := .step init (.promise 0 1 _ (by decide) (.inl rfl) rfl)
  have promised : Reached group b := .step opened
    (.promise 1 1 _ (by decide) (.inr ⟨{}, List.mem_cons_self⟩) rfl)
  refine .step promised (.freeze 1 first rfl (by decide) rfl (by decide) ?_)
  intro row member
  simp [first] at member
  rcases member with rfl | rfl <;> exact List.mem_cons_self

private theorem voted : Reached group bothVoted := by
  have skipped : Reached group one := .step ready
    (.issue 1 lost _ first (some "Shirley") (by decide) rfl rfl rfl)
  have sent : Reached group two := .step skipped
    (.issue 2 clearName _ first (some "") (by decide) rfl rfl rfl)
  exact .step sent (.accept 1 2 clearName _ (by decide) List.mem_cons_self rfl)

private def c := prepare bothVoted 2 3
private def promise := prepare c 1 3
private def table : Replies Command := [(1, (bothVoted.logs 1).disk), (2, (bothVoted.logs 2).disk)]
private def takeover := promise.enter 2 (.leading 3 table)
private def noop : Vote Command := ⟨3, none⟩
private def recovered : Vote Command := ⟨3, some ""⟩
private def fill := accept takeover 2 1 noop
private def clearAgain := accept fill 2 2 recovered
private def later := accept clearAgain 1 2 recovered
private def done := accept later 1 1 noop

private theorem prepared : Reached group takeover := by
  have opened : Reached group c := .step voted (.promise 2 3 _ (by decide) (.inl rfl) rfl)
  have promised : Reached group promise := .step opened
    (.promise 1 3 _ (by decide) (.inr ⟨(bothVoted.logs 2).disk, List.mem_cons_self⟩) rfl)

  have sent : promise.Genuine 3 table := by
    intro row member
    simp [table] at member
    rcases member with rfl | rfl <;> exact List.mem_cons_self

  have ready := freeze_prepare (size := 3) (prepares := 2) (accepts := 2)
    promised rfl (by decide) (by decide) sent (by decide)
  exact .step promised ready.1

private theorem complete : Reached group done := by
  have gap : Reached group fill := .step prepared
    (.issue 1 noop _ table none (by decide) rfl rfl rfl)
  -- C offers another no-op. B's vote for the empty string takes precedence.
  have adopt : Reached group clearAgain := .step gap
    (.issue 2 recovered _ table none (by decide) rfl rfl rfl)
  have high : Reached group later := .step adopt (.accept 1 2 recovered _ (by decide) List.mem_cons_self rfl)
  exact .step high (.accept 1 1 noop _ (by decide) (List.mem_cons_of_mem _ List.mem_cons_self) rfl)

-- B has voted at 3. Its earlier promise for 3 still passes for every slot.
example (s : Slot) : Promise.validBatch group.peers 3 (State.project table 3 s) = true := by
  apply complete.valid_batch (by decide) (by decide)
  exact complete.frozen (p := 2) rfl

-- A delayed accept for Shirley now meets B's higher promise.
example : (done.logs 1).disk.accept 1 lost = none := by rfl

-- A reply from the old ballot cannot turn two copies of B into a quorum.
example : Native.chosen 3 2 2 (replyMask (supporters recovered
    [(0, clearName), (1, recovered), (1, recovered)])) = false := by decide

-- The first and last voters use different bits in the largest group.
example : replyMask [0, 63, 63] = 0x8000000000000001 := by decide

-- C counts its own vote and two replies from B. The mask stays at six.
private theorem heard : Delivery group done [(2, recovered)] [] := by
  have mask : replyMask [1, 1, 2] = 6 := by decide
  refine Delivery.hear_mask (size := 3) (prepares := 2) (accepts := 2) (voters := [1, 1, 2])
    .empty complete (by decide) List.mem_cons_self (by decide) ?_ ?_
  · intro p member
    simp at member
    rcases member with rfl | rfl <;> exact ⟨some "", by decide⟩
  · rw [mask]
    decide

-- Hearing slot two leaves the printer at the start of the log.
example : ¬ ∃ v, (1, v) ∈ [(2, recovered)] := by simp

private theorem printed : Delivery group done [(1, noop), (2, recovered)] [none, some ""] := by
  have both : Delivery group done [(1, noop), (2, recovered)] [] := by
    refine .hear heard [(1, noop), (2, noop)] ?_ rfl
    intro r member
    simp at member
    rcases member with rfl | rfl <;> decide
  have firstPrinted := Delivery.print (v := noop) both (by decide)
  exact Delivery.print (v := recovered) firstPrinted (by decide)

example : complete.execution.Applied [none, some ""] := (printed.sound complete).2

-- A no-op leaves the file alone. Every correction puts the previous
-- name on a receipt, even when the new name has no bytes.
private def correct (file : String × List String) : Command → String × List String
  | none => file
  | some name => (name, file.2 ++ [file.1])

-- If B had saved Shirley first, slot two would erase a different name.
#guard [lost.value, recovered.value].foldl correct ("Dave", []) == ("", ["Dave", "Shirley"])

-- Use the two slots the learner actually delivered in `printed`.
example : Published group done correct ("Dave", []) ⟨2, ("", ["Dave"])⟩ :=
  ⟨_, _, printed, rfl⟩

-- A learned the empty string at ballot one. B has overwritten its
-- vote. The proof record still lets us compare the two choices.
private theorem earlier : Delivery group done [(2, clearName)] [] := by
  refine .hear .empty [(0, clearName), (1, clearName)] ?_ rfl
  intro r member
  simp at member
  rcases member with rfl | rfl <;> decide

example : clearName.value = recovered.value := by
  have old := (earlier.sound complete).1 2 clearName List.mem_cons_self
  have new := (heard.sound complete).1 2 recovered List.mem_cons_self
  exact complete.execution.agreement old new

-- Compare the two learners' answers after recovery.
#guard (QuorumKit.HistoryChecks.Consensus.check [noop.value, clearName.value]
  [⟨1, clearName.value⟩, ⟨2, recovered.value⟩]).isNone

-- Both learners can announce the slot before either prints the log.
-- C tried a no-op in slot two. The first leader proposed the empty string.
example : QuorumKit.Specification.Consensus (complete.execution.Offered 2)
    [⟨"Bob", some ""⟩, ⟨"Alice", some ""⟩] := by
  apply complete.consensus
  refine .tell (.tell .empty "Alice" _ (by decide) ?_) "Bob" _ (by decide) ?_
  · exact ⟨_, _, 1, earlier, List.mem_cons_self⟩
  · exact ⟨_, _, 3, heard, List.mem_cons_self⟩

example : QuorumKit.Specification.PrefixAgreement [[], [none, some ""]] := by
  apply Delivery.prefix_agreement complete
  intro xs member
  simp at member
  rcases member with rfl | rfl
  · exact ⟨_, earlier⟩
  · exact ⟨_, printed⟩

-- A crash leaves the saved votes in the history. A must start a new ballot.
example : Delivery group (done.enter 0 .idle) [(1, noop), (2, recovered)] [none, some ""] :=
  printed.keep (.restart 0)

example : Reached group (done.enter 0 .idle) := .step complete (.restart 0)
example : ((done.enter 0 .idle).logs 0).disk.prepare 1 = none := rfl
example : State.owner group 4 = 0 := rfl

-- The checkpoint tests below keep just the submitted names, newest first.
private def receipts (book : List String) (command : Command) : List String :=
  match command with
  | none => book
  | some name => name :: book

private def emptyTill : Checkpoint (List String) := ⟨0, []⟩
private def closedHole : Checkpoint (List String) := ⟨1, []⟩
private def paid : Checkpoint (List String) := ⟨2, [""]⟩

private theorem saved : Published group done receipts [] paid := ⟨_, _, printed, rfl⟩

-- The empty command cannot earn the first receipt until the no-op is in place.
example : ¬ Delivery group done [(2, recovered)] [some ""] := by
  intro delivery
  obtain ⟨_, chosen⟩ := (delivery.sound complete).2 0 (some "") rfl
  obtain ⟨_, gap⟩ := (printed.sound complete).2 0 none rfl
  have impossible : (some "" : Command) = none := complete.execution.agreement chosen gap
  contradiction

private def disk := trim emptyTill (done.logs 1).disk

-- B saves slot two while the first checkpoint is on the wire.
private def waiting := trim emptyTill (clearAgain.logs 1).disk

example : ((waiting.accept 2 recovered).map (·.install closedHole)).map
    (fun localDisk => localDisk.suffix.accepted 2) = some (some recovered) := rfl

example : (disk.install closedHole).accept 1 ⟨4, some "Bob"⟩ = none := rfl
example : (disk.install closedHole).suffix.accepted 2 = some recovered := rfl
example : (disk.install paid).suffix.accepted 2 = none := rfl
example : (disk.install paid).suffix.promised = 3 := rfl
example : ((disk.install paid).install closedHole).checkpoint = paid := rfl

example {other : Checkpoint (List String)} (sent : Published group done receipts [] other)
    (second : other.cut = 2) : other = paid := Published.same_cut complete sent saved second

end HistoryTests.Takeover
