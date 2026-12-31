import QuorumKit.SegmentedLog.History.Stream

/-!
# When does the replacement disk catch up?

Start after the last restart with any safe cursors. The source stays
available and serves a fixed seal. Each record needs enough credit, a
send, delivery of the frame, a flush, delivery of an ACK and a metadata
commit. The six steps can be arbitrarily far apart. Other packets can
still arrive between them.
-/

namespace QuorumKit.SegmentedLog.Stream

/-- Index steps from zero. `state t` precedes `event t`. A working
retry timer and scheduler keep the sender running. The source retries
missing frames, the receiver flushes and repeats its latest ACK, and
the metadata quorum eventually processes each publication request.
Only a gap between cursors calls for work. Once the last publication
finishes, the whole stream can go quiet. -/
structure Service (feed : Feed) (state : Nat → Flow) (event : Nat → Event) : Prop where
  initial : Safe feed (state 0)
  step : ∀ t, state (t + 1) = (state t).step feed (event t)
  stable : ∀ t, event t ≠ .restart
  credit : ∀ t i, i < feed.records.length → i ≤ (state t).durable → (state t).sent = i →
    ∃ k ≥ t, i < (state k).edge.records ∧ feed.bytes (i + 1) ≤ (state k).edge.bytes
  send : ∀ t, (state t).sent < feed.records.length → ∃ k ≥ t, event k = .send
  frame : ∀ t i (h : i < feed.records.length), i < (state t).sent → (state t).received = i →
    ∃ k ≥ t, event k = .receive feed.id i feed.records[i]
  flush : ∀ t, (state t).durable < (state t).received → ∃ k ≥ t, event k = .flush
  ack : ∀ t, (state t).acknowledged < (state t).durable →
    ∃ k ≥ t, ∃ count window, (state t).durable ≤ count ∧ count ≤ (state k).durable ∧ event k = .ack feed.id count window
  publish : ∀ t, (state t).committed < (state t).acknowledged →
    ∃ k ≥ t, ∃ count, (state t).acknowledged ≤ count ∧ count ≤ (state k).acknowledged ∧ event k = .commit count

namespace Service
variable {feed : Feed} {state : Nat → Flow} {event : Nat → Event}

/-- The eventual delivery of useful ACKs and commits is a liveness
assumption. Safety holds for arbitrary events, including a restart. -/
theorem safe (run : Service feed state event) (t : Nat) : Safe feed (state t) := by
  induction t with
  | zero => exact run.initial
  | succ t prior =>
    rw [run.step]
    exact prior.step _

private structure Later (before after : Flow) : Prop where
  sent : before.sent ≤ after.sent
  received : before.received ≤ after.received
  durable : before.durable ≤ after.durable
  acknowledged : before.acknowledged ≤ after.acknowledged
  committed : before.committed ≤ after.committed
  records : before.edge.records ≤ after.edge.records
  bytes : before.edge.bytes ≤ after.edge.bytes

private theorem advances (run : Service feed state event) (t : Nat) : Later (state t) (state (t + 1)) := by
  rw [run.step]
  have stable := run.stable t
  have flushed := (run.safe t).staged
  cases action : event t <;> simp only [Flow.step] <;> try split
  all_goals try contradiction
  all_goals constructor <;> (try simp only [Window.extend]) <;> omega

/-- With no further crash, even the volatile receive cursor is monotone.
This lets the proof wait for each separate service in turn. -/
private theorem later (run : Service feed state event) {t k : Nat} (le : t ≤ k) :
    Later (state t) (state k) := by
  obtain ⟨delay, rfl⟩ := Nat.exists_eq_add_of_le le
  clear le
  induction delay with
  | zero => constructor <;> exact Nat.le_refl _
  | succ delay prior =>
    obtain ⟨a, b, c, d, e, f, g⟩ := prior
    obtain ⟨h, i, j, k, l, m, n⟩ := run.advances (t + delay)
    exact ⟨Nat.le_trans a h, Nat.le_trans b i, Nat.le_trans c j, Nat.le_trans d k,
      Nat.le_trans e l, Nat.le_trans f m, Nat.le_trans g n⟩

private theorem sent (run : Service feed state event) {t i : Nat}
    (ready : i ≤ (state t).durable) (fits : i < feed.records.length) :
    ∃ k ≥ t, i < (state k).sent := by
  -- A pipeline may already have sent this frame, or it may finish
  -- sending while we wait for credit. Neither case needs a new send.
  by_cases sent : i < (state t).sent
  · exact ⟨t, Nat.le_refl _, sent⟩
  have reached := Nat.le_trans (Nat.le_trans ready (run.safe t).staged) (run.safe t).delivered
  obtain ⟨a, ta, records, bytes⟩ := run.credit t i fits ready (by omega)
  by_cases issued : i < (state a).sent
  · exact ⟨a, ta, issued⟩
  obtain ⟨b, ab, send⟩ := run.send a (by omega)
  refine ⟨b + 1, by omega, ?_⟩
  have safe := run.safe b
  have saved := Nat.le_trans ready (run.later (Nat.le_trans ta ab)).durable
  have atLeast := Nat.le_trans (Nat.le_trans saved safe.staged) safe.delivered
  rw [run.step, send, Flow.step]

  -- A concurrent send may already have used the credit. Otherwise the
  -- next send is for exactly the record whose byte length we checked.
  by_cases same : (state b).sent = i
  · have room := Nat.lt_of_lt_of_le records (run.later ab).records
    have space := Nat.le_trans bytes (run.later ab).bytes
    have within : i + 1 ≤ feed.records.length := fits
    have credit : i + 1 ≤ (state b).edge.records := room
    simp [same, within, credit, space]
  · split <;> (try dsimp only) <;> omega

private theorem received (run : Service feed state event) {t i : Nat}
    (sent : i < (state t).sent) (fits : i < feed.records.length) (prior : i ≤ (state t).durable) :
    ∃ k ≥ t, i < (state k).received := by
  by_cases delivered : i < (state t).received
  · exact ⟨t, Nat.le_refl _, delivered⟩
  have staged := Nat.le_trans prior (run.safe t).staged
  obtain ⟨a, ta, frame⟩ := run.frame t i fits sent (by omega)
  have reached := Nat.le_trans (Nat.le_trans prior (run.later ta).durable) (run.safe a).staged
  have issued := Nat.lt_of_lt_of_le sent (run.later ta).sent
  refine ⟨a + 1, by omega, ?_⟩
  rw [run.step, frame, Flow.step]
  by_cases next : i = (state a).received
  · simp [← next, issued, fits]
  · simp [next, Nat.lt_of_le_of_ne reached next]

private theorem saved (run : Service feed state event) {t i : Nat}
    (sent : i < (state t).sent) (fits : i < feed.records.length) (prior : i ≤ (state t).durable) :
    ∃ k ≥ t, i < (state k).durable := by
  obtain ⟨a, ta, delivered⟩ := run.received sent fits prior
  by_cases flushed : i < (state a).durable
  · exact ⟨a, ta, flushed⟩
  obtain ⟨b, ab, sync⟩ := run.flush a (by omega)
  refine ⟨b + 1, by omega, ?_⟩
  rw [run.step, sync, Flow.step]
  exact Nat.lt_of_lt_of_le delivered (run.later ab).received

private theorem heard (run : Service feed state event) {t i : Nat}
    (saved : i < (state t).durable) : ∃ k ≥ t, i < (state k).acknowledged := by
  by_cases known : i < (state t).acknowledged
  · exact ⟨t, Nat.le_refl _, known⟩
  obtain ⟨a, ta, count, window, covers, fits, ack⟩ := run.ack t (by omega)
  refine ⟨a + 1, by omega, ?_⟩
  rw [run.step, ack, Flow.step]
  -- A late ACK can fail the order check only if the sender has
  -- already heard about a longer durable prefix.
  simp only [true_and, fits, and_true]
  split <;> (try dsimp only) <;> omega

private theorem published (run : Service feed state event) {t i : Nat}
    (saved : i < (state t).durable) : ∃ k ≥ t, i < (state k).committed := by
  obtain ⟨a, ta, heard⟩ := run.heard saved
  by_cases done : i < (state a).committed
  · exact ⟨a, ta, done⟩
  obtain ⟨b, ab, last, reported, known, publish⟩ := run.publish a (by omega)
  refine ⟨b + 1, by omega, ?_⟩
  rw [run.step, publish, Flow.step]
  split <;> (try dsimp only) <;> omega

/-- Induct on the requested count, including an empty seal. Publication
of `i` records implies the first `i` have already reached the disk. -/
theorem reaches (run : Service feed state event) (n : Nat) (fits : n ≤ feed.records.length) :
    ∃ t, n ≤ (state t).committed := by
  induction n with
  | zero => exact ⟨0, Nat.zero_le _⟩
  | succ i prior =>
    obtain ⟨t, committed⟩ := prior (by omega)
    have ready := Nat.le_trans (Nat.le_trans committed (run.safe t).published) (run.safe t).saved
    obtain ⟨a, ta, issued⟩ := run.sent ready fits
    obtain ⟨b, _, durable⟩ := run.saved issued fits (Nat.le_trans ready (run.later ta).durable)
    obtain ⟨k, _, done⟩ := run.published durable
    exact ⟨k, done⟩

theorem catches_up (run : Service feed state event) :
    ∃ t, ∀ k ≥ t, (state k).committed = feed.records.length := by
  obtain ⟨t, full⟩ := run.reaches feed.records.length (Nat.le_refl _)
  refine ⟨t, fun k later => ?_⟩
  have lower := Nat.le_trans full (run.later later).committed
  obtain ⟨a, b, c, d, e, _, _⟩ := run.safe k
  omega

end Service
end QuorumKit.SegmentedLog.Stream
