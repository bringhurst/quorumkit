import QuorumKit.SWIM.Wire

/-!
# Which probe did B forward?

C answered A's probe through B. A must see B as the sender, C as the
subject and all the reports in the order B sent them. Check the bytes
in both directions before passing the packet to the detector.
-/

namespace QuorumKit.SWIM.History.Wire
open SWIM.Wire

private theorem width (x : Nat) : (word x).length = 8 :=
  Foundation.BigEndian.bytes_length 8 x

private theorem field {x : Nat} (small : x < 2^64) (rest : List UInt8) :
    readWord (word x ++ rest) = (x, rest) := by
  unfold readWord
  rw [List.take_left' (width x), List.drop_left' (width x)]
  exact congrArg (·, rest) (Foundation.BigEndian.roundTrip (n := 8) small)

private theorem report_size (rs : List Report) : (rs.flatMap report).length = rs.length * 17 := by
  induction rs with
  | nil => rfl
  | cons r rs ih =>
    rw [List.flatMap_cons, List.length_append, ih, List.length_cons]
    simp [report, width, Nat.add_mul, Nat.add_comm]

private theorem reports (rs : List Report)
    (small : ∀ r ∈ rs, r.subject < 2^64 ∧ r.incarnation < 2^64) :
    readReports rs.length (rs.flatMap report) = some rs := by
  induction rs with
  | nil => rfl
  | cons r rs ih =>
    obtain ⟨subject, incarnation⟩ := small r (by simp)
    have tail := ih fun item mem => small item (List.mem_cons_of_mem _ mem)

    rw [List.length_cons, List.flatMap_cons]
    cases r with
    | mk node version state =>
      cases state <;> simp [report, Health.rank, Health.ofRank, readReports, List.append_assoc,
        field subject, field incarnation, tail]

private theorem read_body {sender : Node} {d : Datagram} (small : fits sender d) :
    readBody (body d) = some d := by
  simp [fits] at small
  obtain ⟨⟨count, _, dst, observer, boot, seq, subject⟩, news⟩ := small
  have n : d.reports.length.toUInt8.toNat = d.reports.length := by
    simp [Nat.mod_eq_of_lt (show d.reports.length < 256 by omega)]

  have batch := reports d.reports news
  obtain ⟨⟨to, message⟩, rs⟩ := d
  cases message <;> simp only [Message.probeId] at observer boot seq subject

  -- The tag chooses the constructor. All four carry the same probe fields.
  all_goals
    simp only [body, kind, Message.probeId, List.append_assoc, List.cons_append,
      List.nil_append, readBody, List.length_append, report_size, n, width,
      ← Nat.add_assoc, Nat.reduceAdd, field dst, field observer, field boot, field seq,
      field subject, batch]
    simp [guard]

/-- Every field, including the boot number and the last report, survives
encoding on a link where the host identifies the sender. -/
theorem round_trip {sender : Node} {d : Datagram} (small : fits sender d) :
    (encode sender d).bind (decode sender) = some d := by
  have count := (of_decide_eq_true (Bool.and_eq_true_iff.mp small).1).1
  let header := "SWIM1".toUTF8.data.toList ++ word sender
  have head : header.length = 13 := by
    rw [List.length_append, width]
    rfl

  let bytes := (header ++ body d).toByteArray
  have encoded : encode sender d = some bytes := by
    simp only [encode, small, ite_true]
    rfl

  have size : bytes.size = 55 + d.reports.length * 17 := by
    simp only [bytes, List.size_toByteArray, body, List.length_append, head, width,
      List.length_cons, List.length_nil, report_size, ← Nat.add_assoc, Nat.reduceAdd]
  have valid : 55 ≤ bytes.size ∧ bytes.size ≤ maxSize := by
    unfold maxSize
    omega

  have payload : bytes.data.toList.drop 13 = body d := by
    simpa only [bytes, List.toList_data_toByteArray] using List.drop_left' (l₂ := body d) head

  rw [encoded, Option.bind_some, decode]
  simp [guard, valid, payload, read_body small, encoded]

/-- Any accepted input is the complete packet for this sender. -/
theorem complete {sender : Node} {bytes : ByteArray} {d : Datagram}
    (accepted : decode sender bytes = some d) : encode sender d = some bytes := by
  simp [decode, guard, Option.bind_eq_some_iff] at accepted
  exact accepted.2.2

/-- The sender field matches the identity the host authenticated on
this hop. A forwarded reply names the helper here. -/
theorem sender_id {sender : Node} {bytes : ByteArray} {d : Datagram}
    (accepted : decode sender bytes = some d) :
    (readWord (bytes.data.toList.drop 5)).1 = sender := by
  have encoded := complete accepted
  unfold encode at encoded
  split at encoded
  · rename_i valid
    have small := (of_decide_eq_true (Bool.and_eq_true_iff.mp valid).1).2.1
    have size : "SWIM1".toUTF8.data.toList.length = 5 := rfl
    cases Option.some.inj encoded
    simp only [List.toList_data_toByteArray, List.append_assoc, List.drop_left' size, field small]
  · contradiction

/-- Network delivery has exactly the effects of a local receive event,
including refusal when the destination or the roster check fails. -/
theorem delivery (desk : Detector) (now : Nat) {sender : Node} {d : Datagram}
    (small : fits sender d) :
    (encode sender d).bind (desk.receive now sender) = desk.step now (.receive sender d) := by
  let step := fun data => desk.step now (.receive sender data)
  exact (Option.bind_assoc (encode sender d) (decode sender) step).symm.trans
    (congrArg (·.bind step) (round_trip small))

end QuorumKit.SWIM.History.Wire
