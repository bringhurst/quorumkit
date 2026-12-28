import QuorumKit.SWIM.History

/-!
# Can a late reply from C stop the next probe?

Start a probe at 10 ms. Ask B and D for help at 13. Try a direct
answer, a relay, a lost reply and a pause at A. Start another probe
in the same clock tick and replay the old timer.
-/

namespace HistoryTests.SWIM
open QuorumKit.SWIM QuorumKit.SWIM.History

private def a : Peer := { localId := 1, boot := 7 }
private def id : Probe := ⟨1, 7, 1, 3⟩
private def first : Attempt := ⟨id, [2, 4], 10, 13, 20, .direct⟩
private def direct : Peer := { a with sequence := 1, pending := some first }
private def asking : Peer := { direct with pending := some { first with phase := .indirect } }
private def idle : Peer := { direct with pending := none }
private def last : Timer := ⟨id, .indirect, 20⟩

-- A pair can probe directly. Each helper must be a different node.
#guard (a.probe 10 3 [] 3 9).isSome
#guard (a.probe 10 3 [2] 3 8).isNone
#guard (a.probe 10 3 [2] 0 10).isNone
#guard (a.probe 10 1 [] 3 10).isNone
#guard [[1], [3], [2, 2]].all fun hs => (a.probe 10 3 hs 3 10).isNone
#guard (direct.probe 11 4 [] 3 10).isNone
#guard (asking.probe 14 4 [] 3 10).isNone

#guard a.probe 10 3 [2, 4] 3 10 = some { next := direct, send := [⟨3, .ping id⟩] }
#guard direct.timer = some first.timer
#guard direct.timeout 12 first.timer = { next := direct }
#guard direct.timeout 13 first.timer =
  { next := asking, send := [⟨2, .request id⟩, ⟨4, .request id⟩] }
#guard asking.timer = some last
#guard asking.timeout 20 first.timer = { next := asking }
#guard asking.timeout 19 last = { next := asking }
#guard asking.timeout 20 { last with due := 19 } = { next := asking }
#guard asking.timeout 20 { last with phase := .direct } = { next := asking }

-- Drop both indirect replies. A records when it woke and when the probe expired.
#guard asking.timeout 20 last = { next := idle, result := some ⟨id, 10, 20, 20, .missed⟩ }
#guard direct.timeout 20 first.timer = { next := idle, result := some ⟨id, 10, 20, 20, .missed⟩ }
#guard direct.timeout 90 first.timer =
  { next := idle, result := some ⟨id, 10, 20, 90, .missed⟩ }
#guard idle.timeout 90 last = { next := idle }
#guard idle.receive 90 3 (.ack id) = { next := idle }

-- A direct reply can finish either phase. At exactly 20 ms the timer wins.
#guard direct.receive 9 3 (.ack id) = { next := direct }
#guard direct.receive 10 3 (.ack id) =
  { next := idle, result := some ⟨id, 10, 20, 10, .answered none⟩ }
#guard asking.receive 19 3 (.ack id) =
  { next := idle, result := some ⟨id, 10, 20, 19, .answered none⟩ }
#guard asking.receive 20 3 (.ack id) = { next := asking }
#guard asking.receive 20 2 (.forwarded id) = { next := asking }
#guard asking.receive 19 4 (.forwarded id) =
  { next := idle, result := some ⟨id, 10, 20, 19, .answered (some 4)⟩ }

-- Check the sender, phase and whole probe. A different observer's ACK goes back to it.
#guard direct.receive 11 2 (.forwarded id) = { next := direct }
#guard asking.receive 14 5 (.forwarded id) = { next := asking }
#guard asking.receive 14 2 (.ack id) = { next := asking }
#guard asking.receive 14 2 (.forwarded { id with observer := 5 }) = { next := asking }
#guard asking.receive 14 3 (.ack { id with observer := 5 }) =
  { next := asking, send := [⟨5, .forwarded { id with observer := 5 }⟩] }

#guard [{ id with boot := 8 }, { id with sequence := 2 }, { id with subject := 5 }].all fun other =>
  asking.receive 14 other.subject (.ack other) == { next := asking } &&
  asking.receive 14 2 (.forwarded other) == { next := asking } &&
  asking.timeout 20 { last with probe := other } == { next := asking }

-- Handle B's traffic during A's own probe. Keep A's timer armed.
private def fromB : Probe := ⟨2, 9, 1, 3⟩
#guard direct.receive 11 2 (.request fromB) = { next := direct, send := [⟨3, .ping fromB⟩] }
#guard direct.receive 11 4 (.request fromB) = { next := direct }
#guard direct.receive 11 2 (.request { fromB with subject := 2 }) = { next := direct }
#guard direct.receive 11 2 (.request { fromB with subject := 1 }) = { next := direct }
#guard direct.receive 11 2 (.ping fromB) = { next := direct }
#guard direct.receive 11 2 (.ping { fromB with subject := 1 }) =
  { next := direct, send := [⟨2, .ack { fromB with subject := 1 }⟩] }
#guard direct.receive 11 4 (.ping { fromB with subject := 1 }) =
  { next := direct, send := [⟨4, .ack { fromB with subject := 1 }⟩] }
#guard direct.receive 11 1 (.ping { fromB with subject := 1 }) = { next := direct }
#guard direct.receive 11 4 (.ping { id with subject := 1 }) = { next := direct }
#guard direct.receive 11 3 (.ack { id with observer := 3 }) = { next := direct }

private def again := { id with sequence := 2 }
private def second : Peer :=
  { idle with sequence := 2, pending := some { first with probe := again } }

-- A direct reply finished at 10. Even the old and new due times coincide.
private theorem repeated : Run idle second := by
  have sent : idle.probe 10 3 [2, 4] 3 10 =
      some { next := second, send := [⟨3, .ping again⟩] } := rfl
  exact .probe (.idle rfl) sent

example (now : Nat) : second.timeout now first.timer = { next := second } :=
  repeated.old_timer (Or.inr (by decide))

#guard second.receive 11 3 (.ack id) = { next := second }
#guard second.receive 11 3 (.ack again) =
  { next := { idle with sequence := 2 }, result := some ⟨again, 10, 20, 11, .answered none⟩ }

-- A reboot reuses the sequence number. The host chooses a fresh boot number.
private def reboot := { a with boot := 8 }
example {p : Peer} (run : Run reboot p) (now sender : Nat) :
    (p.receive now sender (.ack id)).result = none ∧
    (p.receive now sender (.forwarded id)).result = none :=
  run.old_reply sender (Or.inl (by decide))

end HistoryTests.SWIM
