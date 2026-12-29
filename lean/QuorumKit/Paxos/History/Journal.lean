import QuorumKit.Paxos.History.Refinement

/-!
# Can B open the journal at the last reply?

B saves a promise and votes twice. The second vote takes the same slot
at a higher ballot. Replay from the beginning, then from a base written
between the two votes. Both paths must end with the same complete disk.
Keep the first vote in the history used to justify an earlier receipt.

See Lamport, *Paxos Made Simple*, §§2.2 and 2.5. We assume a crash leaves
one published prefix and each reply waits for its save.
-/

namespace QuorumKit.Paxos.Journal

namespace Cursor

/-- A successful save advances exactly one sequence without wraparound.
The new file starts empty. An append includes the whole batch. -/
theorem planned {p next : Cursor} {size : Nat} (ok : p.plan size = some next) :
    p.valid ∧ next.valid ∧ next.sequence = p.sequence + 1 ∧
    ((next.base = next.sequence ∧ next.bytes = 0) ∨
      (0 < size ∧ next.base = p.base ∧ next.bytes = p.bytes + size)) := by
  unfold plan at ok
  split at ok
  · contradiction
  split at ok
  · contradiction

  -- Count the batch only on the append path. A new base resets both
  -- the byte count and the number of batches to zero.
  split at ok <;> cases ok <;> simp [valid, minBatch, maxBatch, maxBatches, maxBytes] at * <;> omega

/-- A save cannot drop a suffix that still fits. This is the ordinary
promise and vote path. An installation always starts a new base. -/
theorem append {p : Cursor} {size : Nat} (live : p.valid) (room : p.sequence + 1 < 2^64)
    (legal : minBatch ≤ size ∧ size ≤ maxBatch) (count : p.sequence - p.base < maxBatches)
    (space : p.bytes + size ≤ maxBytes) :
    p.plan size = some ⟨p.base, p.sequence + 1, p.bytes + size⟩ := by
  have positive : size ≠ 0 := by
    unfold minBatch at legal
    omega

  simp [plan, live, Nat.not_le.mpr room, positive, Nat.not_lt.mpr legal.1,
    Nat.not_lt.mpr legal.2, Nat.ne_of_lt count, Nat.not_lt.mpr space]

end Cursor

variable {α σ : Type} [DecidableEq α] {base disk saved : Compact α σ}
  {changes : List (Change α σ)}

/-- Replacing a published prefix by its recovered image preserves every
later result, including a refusal. A batch can contain several votes. -/
theorem rotate (opened : replay base changes = some disk) (later : List (Change α σ)) :
    replay base (changes ++ later) = replay disk later := by
  unfold replay at *
  rw [List.foldlM_append, opened]
  rfl

/-- Publishing a takeover in one batch or several gives the same result
once all its changes have reached the disk. -/
theorem recover_eq (batches : List (List (Change α σ))) :
    recover base batches = replay base batches.flatten := by
  induction batches generalizing base with
  | nil => rfl
  | cons batch rest ih =>
    simp only [recover, List.foldlM_cons, List.flatten_cons, replay, List.foldlM_append]
    cases opened : batch.foldlM apply base with
    | none => rfl
    | some disk => exact ih (base := disk)

/-- Suppress a duplicate only after checking the current promise, slot
and full value. A successful retry leaves every other slot alone. -/
theorem accept {s : Slot} {v : Vote α} (allowed : disk.accept s v = some saved) :
    replay disk (vote disk s v) = some saved := by
  unfold vote
  split
  · rename_i same
    unfold Compact.accept at allowed
    split at allowed
    · obtain ⟨suffix, legal, rfl⟩ := Option.map_eq_some_iff.mp allowed
      simp [Acceptor.accept] at legal

      have unchanged : (fun i => if i = s then some v else disk.suffix.accepted i) =
          disk.suffix.accepted := by
        funext i
        split
        · subst i
          exact same.2.symm
        · rfl

      rw [← legal.2, unchanged, ← same.1]
      rfl
    · contradiction
  · simpa [replay, apply] using allowed

end QuorumKit.Paxos.Journal

namespace QuorumKit.Paxos.History.Compaction
open Journal

variable {α σ : Type} [DecidableEq α] {group : Configuration} {update : σ → α → σ}
  {initial : σ} {cluster next : Cluster α σ}

/-- Each peer replays only its own changes. A restart or an election
that freezes a quorum adds nothing to the journal. -/
theorem Run.replay (run : Run group update initial cluster) (p : Peer) :
    Journal.replay (Journal.start initial) (cluster.journal p) = some (cluster.disk p) := by
  induction run with
  | start => rfl
  | @step before after prior event ih =>
    cases event with
    | freeze | restart => exact ih
    | install peer copy _ =>
      by_cases same : p = peer
      · subst peer
        simp only [Cluster.install, Cluster.append, ↓reduceIte, rotate ih]
        rfl
      · simpa [Cluster.install, Cluster.append, same] using ih
    | promise peer b image _ _ saved =>
      by_cases same : p = peer
      · subst peer
        simp only [Cluster.promise, Cluster.append, ↓reduceIte, rotate ih]
        simpa [Journal.replay, Journal.apply] using saved
      · simpa [Cluster.promise, Cluster.append, same] using ih
    | accept _ _ _ _ _ _ saved | issue _ _ _ _ _ _ _ saved =>
      simp only [Cluster.vote, Cluster.append]
      split
      · subst p
        rw [rotate ih]
        exact Journal.accept saved
      · exact ih

/-- Keep a base at a publication boundary. The next batch may include
both a promise and the votes from a takeover. -/
theorem Run.resume (before : Run group update initial cluster) (after : Run group update initial next)
    {p : Peer} (batches : List (List (Change α σ)))
    (extendsBy : next.journal p = cluster.journal p ++ batches.flatten) :
    Journal.recover (cluster.disk p) batches = some (next.disk p) := by
  rw [recover_eq, ← rotate (before.replay p), ← extendsBy]
  exact after.replay p

/-- A promise can reach A after B has restarted. Its ballot still sets
a floor on every accept B can grant. -/
theorem Run.promise (run : Run group update initial cluster) {p : Peer} {disk : Compact α σ}
    (opened : Journal.replay (Journal.start initial) (cluster.journal p) = some disk)
    {b image} (sent : (b, image) ∈ (cluster.history.logs p).promises) : b ≤ disk.suffix.promised := by
  rw [run.replay, Option.some.injEq] at opened
  subst disk
  rw [run.refines.disk p]
  exact ((run.refines.reached.recorded p).report sent).floor

/-- After rotation the voter may have no bytes left for an old vote.
Its checkpoint covers that slot, or the suffix has a vote at least as
recent. The current promise covers both cases. -/
theorem Run.vote (run : Run group update initial cluster) {p : Peer} {disk : Compact α σ}
    (opened : Journal.replay (Journal.start initial) (cluster.journal p) = some disk)
    {s v} (sent : (s, v) ∈ (cluster.history.logs p).votes) :
    v.ballot ≤ disk.suffix.promised ∧
    ((s ≤ disk.checkpoint.cut ∧ Published group cluster.history update initial disk.checkpoint) ∨
      ∃ w, disk.suffix.accepted s = some w ∧ v.ballot ≤ w.ballot ∧ (v.ballot = w.ballot → v = w)) := by
  rw [run.replay, Option.some.injEq] at opened
  subst disk

  obtain ⟨w, found, lower, upper, same⟩ := (run.refines.reached.recorded p).covered sent
  rw [run.refines.disk p]
  refine ⟨UInt64.le_trans lower upper, ?_⟩
  rcases Nat.lt_or_ge (cluster.disk p).checkpoint.cut s with live | closed
  · right
    exact ⟨w, by simp [trim, Acceptor.afterCut, live, found], lower, same⟩
  · exact .inl ⟨closed, run.refines.current p⟩

end QuorumKit.Paxos.History.Compaction
