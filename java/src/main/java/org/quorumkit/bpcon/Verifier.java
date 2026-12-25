package org.quorumkit.bpcon;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.Objects;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.bpcon.VerificationException.Reason;
import org.quorumkit.internal.NativeHandle;
import org.quorumkit.machine.Codec;

/// Can Ada check the receipt after the shop closes? Verify every signature against the trusted
/// drawing before giving the bytes to her codec. The native check needs no network or disk.
///
/// @param <T> the shop's immutable command type
@NullMarked
public final class Verifier<T> {
  private final Codec<T> codec;

  /// Use one deterministic encoding per command. Share the verifier between threads only if the
  /// codec can run on those threads at the same time.
  ///
  /// @param codec the shop's encoding of a winning value
  public Verifier(Codec<T> codec) {
    this.codec = Objects.requireNonNull(codec);
  }

  /// Check a receipt for this drawing. Run on the calling thread, including a virtual thread. A
  /// codec must reproduce every byte of the signed value.
  ///
  /// @param drawing the drawing the customer entered
  /// @param evidence untrusted receipt from the cashier
  /// @return a checked decision for this drawing
  /// @throws VerificationException if verification or decoding fails
  public VerifiedDecision<T> verify(Drawing drawing, Certificate evidence) {
    var request = request(drawing, evidence.bytes());
    ByteBuffer result;
    try {
      result = NativeHandle.verifyDrawing(request);
    } catch (IllegalStateException unavailable) {
      throw new VerificationException(Reason.UNAVAILABLE, unavailable);
    }

    byte status = result.get();
    if (status != 0) {
      throw new VerificationException(
          switch (status) {
            case 1 -> Reason.INVALID_DRAWING;
            case 2 -> Reason.MALFORMED;
            case 3 -> Reason.WRONG_STATEMENT;
            case 4 -> Reason.BAD_SIGNERS;
            case 5 -> Reason.BAD_SIGNATURE;
            default -> Reason.UNAVAILABLE;
          });
    }

    long round = result.getLong();
    var bytes = new byte[result.remaining()];
    result.get(bytes);
    return new Checked<>(drawing, round, decode(bytes));
  }

  private T decode(byte[] bytes) {
    // A decoder can replace a malformed name or change the input array.
    // Compare against the untouched bytes that the voters signed.
    T value;
    byte[] encoded;
    try {
      value = Objects.requireNonNull(codec.decode(bytes.clone()));
      encoded = codec.encode(value);
    } catch (RuntimeException failure) {
      throw new VerificationException(Reason.INVALID_VALUE, failure);
    }

    if (!Arrays.equals(bytes, encoded)) {
      throw new VerificationException(Reason.INVALID_VALUE);
    }
    return value;
  }

  private static byte[] request(Drawing drawing, byte[] receipt) {
    var group = drawing.group().getBytes(UTF_8);
    int count = drawing.voters().size();
    var request =
        ByteBuffer.allocate(
            Integer.BYTES + group.length + 2 * Long.BYTES + 1 + count * 32 + receipt.length);
    request
        .putInt(group.length)
        .put(group)
        .putLong(drawing.configuration())
        .putLong(drawing.slot())
        .put((byte) count);
    for (var voter : drawing.voters()) {
      request.put(voter.bytes());
    }
    return request.put(receipt).array();
  }

  @NullMarked
  static final class Checked<T> implements VerifiedDecision<T> {
    private final Drawing drawing;
    private final long round;
    private final T value;

    private Checked(Drawing drawing, long round, T value) {
      this.drawing = drawing;
      this.round = round;
      this.value = value;
    }

    @Override
    public Drawing drawing() {
      return drawing;
    }

    @Override
    public long round() {
      return round;
    }

    @Override
    public T value() {
      return value;
    }
  }
}
