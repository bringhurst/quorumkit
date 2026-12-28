import QuorumKit.SWIM.Native
import QuorumKit.SWIM.History.Detector
import QuorumKit.SWIM.History.Wire

/-!
# What can the host copy after one call?

A asks B and D for help. The host gets both packets in order, a new
timer and no result yet. Check all fields against the same step. A
refusal gives the host no new frame to install.
-/

namespace QuorumKit.SWIM.History.Native
open QuorumKit.SWIM.Native

private def fields (xs : Array UInt64) := xs.toList.map UInt64.toNat

private theorem exact_words {ns : List Nat} {xs : Array UInt64} (ok : words ns = some xs) :
    fields xs = ns := by
  simp [words, guard, Option.bind_eq_some_iff] at ok
  obtain ⟨small, rfl⟩ := ok
  simp only [fields, List.map_map]
  exact List.map_congr_left (fun n mem => UInt64.toNat_ofNat_of_lt' (small n mem)) |>.trans
    (List.map_id _)

/-- If the host can take the step, every item fits. Follow the same
list through the conversion to rule out missing or reordered items. -/
private theorem items {encode : α → Option β} {read : β → γ} {want : α → γ}
    (one : ∀ {x y}, encode x = some y → read y = want x)
    {xs : List α} {ys : List β} (ok : xs.mapM encode = some ys) :
    ys.map read = xs.map want := by
  induction xs generalizing ys with
  | nil => simp_all
  | cons x xs ih =>
    simp [List.mapM_cons, Option.bind_eq_some_iff] at ok
    obtain ⟨y, first, rest, later, rfl⟩ := ok
    simp only [List.map_cons, one first, ih later]

private def unpack (sender : Node) (p : UInt64 × ByteArray) :=
  (p.1.toNat, SWIM.Wire.decode sender p.2)

private theorem routed {sender : Node} {d : Datagram} {p : UInt64 × ByteArray}
    (ok : packet sender d = some p) : unpack sender p = (d.packet.to, some d) := by
  simp [packet, Option.bind_eq_some_iff] at ok
  obtain ⟨bytes, sent, rfl⟩ := ok
  have small : SWIM.Wire.fits sender d := by
    unfold SWIM.Wire.encode at sent
    split at sent <;> first | assumption | contradiction

  have decoded := Wire.round_trip small
  simp [SWIM.Wire.fits] at small
  obtain ⟨⟨_, _, dst, _⟩, _⟩ := small

  rw [sent, Option.bind_some] at decoded
  exact Prod.ext (UInt64.toNat_ofNat_of_lt' dst) decoded

/-- The timer words the host saves name the original probe or alarm. -/
theorem probe_timer (t : Timer) : readTimer (probeTimer t) = some (.timeout t) := by
  obtain ⟨⟨_, _, _, _⟩, phase, _⟩ := t
  cases phase <;> rfl

theorem alarm (a : Alarm) : readTimer (suspicion a) = some (.expire a) := by
  cases a
  rfl

/-- Compare the host's complete view with the detector's output. -/
structure Matches (f : Frame) (out : Detector.Result) : Prop where
  next : f.next = out.next
  owner : (incarnation f).toNat = out.next.owner.incarnation
  deadline : ∀ a ∈ out.next.peer.pending, a.deadline < 2^64
  packets : (packets f).toList.map (unpack out.next.peer.localId) =
    out.send.map (fun d => (d.packet.to, some d))
  timers : (timers f).toList.map fields = schedule out.next
  changes : (changes f).toList.map fields = out.changed.map observation
  result : fields (result f) = outcome out.next.sampled out.result

theorem exported {f : Frame} {out : Detector.Result} (ok : frame out = some f) : Matches f out := by
  simp [frame, guard, Option.bind_eq_some_iff] at ok
  obtain ⟨small, limit, send, sent, tokens, timed, rows, changed, result, done, rfl⟩ := ok

  refine ⟨rfl, UInt64.toNat_ofNat_of_lt' small, ?_, ?_, ?_, ?_, exact_words done⟩
  · intro a active
    change out.next.peer.pending = some a at active
    simpa [active] using limit
  · simpa only [packets, List.toList_toArray] using items (fun h => routed h) sent
  · simpa only [timers, List.toList_toArray, List.map_id] using
      items (want := id) (fun h => exact_words h) timed
  · simpa only [changes, List.toList_toArray] using
      items (want := observation) (encode := words ∘ observation) (fun h => exact_words h) changed

private theorem finished {input : Option Detector.Result} {f : Frame} (ok : finish input = .ok f) :
    ∃ out, input = some out ∧ Matches f out := by
  cases input with
  | none => contradiction
  | some out =>
    unfold finish at ok
    cases ready : frame out with
    | none => simp [ready] at ok
    | some next =>
      simp [ready] at ok
      exact ⟨out, rfl, ok ▸ exported ready⟩

/-- The initial rows all come from the same call to `Detector.start`.
This gives the host a starting point for `Session` before the first ping. -/
theorem opened {node boot now wait period grace copies room : UInt64}
    {others : Array (Option Report)} {f : Frame}
    (ok : openPeer node boot now wait period grace copies room others = .ok f) :
    ∃ rows, others.toList.mapM id = some rows ∧
      Detector.start ⟨wait.toNat, period.toNat, grace.toNat, copies.toNat, room.toNat⟩
        node.toNat boot.toNat now.toNat rows = some f.next ∧
      Matches f ⟨f.next, [], none, f.next.rows⟩ := by
  unfold openPeer at ok
  obtain ⟨out, started, same⟩ := finished ok
  simp [guard, Option.bind_eq_some_iff] at started
  obtain ⟨_, rows, initial, d, start, rfl⟩ := started
  refine ⟨rows, initial, ?_⟩
  rw [same.next]
  exact ⟨start, same⟩

/-- The host passes in the sender it authenticated. Check the original
bytes with the same sender before releasing any effects. -/
theorem received (before : Frame) (now sender : UInt64) (bytes : ByteArray) :
    receive before now sender bytes = finish (before.next.receive now.toNat sender.toNat bytes) := by
  unfold receive step Detector.receive
  cases SWIM.Wire.decode sender.toNat bytes <;> rfl

/-- The witness is the single event accepted by the detector. Extend
its history with every outgoing report before any packets can get lost. -/
theorem accepted {first : Detector} {before after : Frame} {sent : List Report}
    {now : UInt64} {input : Option Event} (prior : Session first before.next sent)
    (ok : step before now input = .ok after) :
    ∃ event out, input = some event ∧ before.next.step now.toNat event = some out ∧
      Matches after out ∧ Session first after.next (sent ++ out.send.flatMap Datagram.reports) := by
  obtain ⟨out, ran, same⟩ := finished ok
  obtain ⟨event, parsed, moved⟩ := Option.bind_eq_some_iff.mp ran

  exact ⟨event, out, parsed, moved, same, same.next.symm ▸ prior.step moved⟩

end QuorumKit.SWIM.History.Native
