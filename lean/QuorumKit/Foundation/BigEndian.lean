/-!
# What number did the other door send?

A sends 258 in two bytes, 1 then 2. Read those bytes between a tag and
a name. Neither neighbor should affect the answer. Check that the number
fits the field before relying on the round trip.
-/

namespace QuorumKit.Foundation.BigEndian

def bytes : Nat → Nat → List UInt8
  | 0, _ => []
  | n + 1, x => bytes n (x / 256) ++ [UInt8.ofNat x]

/-- Start with the low byte. Each division exposes the byte that
belongs just in front of it. Build the list once, from right to left. -/
private def prepend : Nat → Nat → List UInt8 → List UInt8
  | 0, _, rest => rest
  | n + 1, x, rest => prepend n (x / 256) (UInt8.ofNat x :: rest)

private def encode (n x : Nat) := prepend n x []

/-- The compiler can use the loop at every width. Induct with an
arbitrary suffix since each step adds the next low byte to it. -/
@[csimp] private theorem bytes_eq_encode : bytes = encode := by
  have suffix (n x : Nat) (rest : List UInt8) : prepend n x rest = bytes n x ++ rest := by
    induction n generalizing x rest with
    | zero => rfl
    | succ n ih => simp [prepend, ih, bytes, List.append_assoc]

  funext n x
  simp [encode, suffix]

def decode (field : List UInt8) : Nat :=
  field.foldl (fun value byte => 256 * value + byte.toNat) 0

def read (data : ByteArray) (pos width : Nat) : Option Nat :=
  if pos + width ≤ data.size then some (decode (data.extract pos (pos + width)).data.toList)
  else none

theorem bytes_length (n x : Nat) : (bytes n x).length = n := by
  induction n generalizing x <;> simp_all [bytes]

theorem roundTrip {n x : Nat} (fits : x < 256 ^ n) : decode (bytes n x) = x := by
  induction n generalizing x with
  | zero =>
    simp at fits
    simp [bytes, decode, fits]
  | succ n ih =>
    rw [Nat.pow_succ] at fits
    have high := ih (x := x / 256) (by omega)
    simp only [bytes, decode, List.foldl_append, List.foldl_cons, List.foldl_nil] at *
    rw [high]
    change 256 * (x / 256) + x % 256 = x
    omega

theorem sameNumber {n x y : Nat} (a : x < 256 ^ n) (b : y < 256 ^ n)
    (same : bytes n x = bytes n y) : x = y := by
  exact (roundTrip a).symm.trans ((congrArg decode same).trans (roundTrip b))

theorem read_field (before after : ByteArray) {n x : Nat} (fits : x < 256 ^ n) :
    read (before ++ (bytes n x).toByteArray ++ after) before.size n = some x := by
  have size : (bytes n x).toByteArray.size = n := by simp [bytes_length]
  have field : (before ++ ((bytes n x).toByteArray ++ after)).extract before.size (before.size + n) =
      (bytes n x).toByteArray := by
    exact (ByteArray.extract_append_size_add (i := 0) (j := n)).trans
      (ByteArray.extract_append_eq_left size.symm)
  rw [read, ByteArray.append_assoc, field]
  simp [bytes_length, roundTrip fits]

end QuorumKit.Foundation.BigEndian
