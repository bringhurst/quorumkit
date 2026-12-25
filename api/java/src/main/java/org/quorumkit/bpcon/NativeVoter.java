package org.quorumkit.bpcon;

import com.google.errorprone.annotations.Var;
import java.nio.ByteBuffer;
import java.util.List;
import java.util.function.Function;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.bpcon.RefusalException.Reason;
import org.quorumkit.internal.NativeHandle;

/// What goes across the native call? Every step starts from the last disk. The C voter returns the
/// next disk and the exact text to sign. Both signing keys stay with the Java host.
@NullMarked
final class NativeVoter {
  // Operation numbers in api/java/native/bpcon/voter.cpp.
  private static final byte CREATE = 0;
  private static final byte STATUS = 1;
  private static final byte PREPARE = 2;
  private static final byte APPROVE = 3;
  private static final byte CAST = 4;
  private static final byte PACK = 5;

  private final byte[] seat;
  private final int voters;

  NativeVoter(Drawing drawing, int peer) {
    var header = drawing.header();
    seat = ByteBuffer.allocate(header.length + 1).put(header).put((byte) peer).array();
    voters = drawing.voters().size();
  }

  byte[] create() {
    return rest(call(ByteBuffer.allocate(1 + seat.length).put(CREATE).put(seat)));
  }

  private ByteBuffer request(byte operation, byte[] image, int extra) {
    return ByteBuffer.allocate(1 + seat.length + Integer.BYTES + image.length + extra)
        .put(operation)
        .put(seat)
        .putInt(image.length)
        .put(image);
  }

  Voter.Status status(byte[] image) {
    var reply = call(request(STATUS, image, 0));
    return new Voter.Status(reply.getLong(), reply.getLong(), reply.getLong(), reply.getInt());
  }

  ByteBuffer prepare(byte[] image, long round) {
    return call(request(PREPARE, image, Long.BYTES).putLong(round));
  }

  ByteBuffer approve(byte[] image, Proposal proposal, long prior, List<Report> reports) {
    var evidence = proof(reports, voters, Report::bytes);
    var request = propose(APPROVE, image, proposal, Long.BYTES + evidence.length);
    return call(request.putLong(prior).put(evidence));
  }

  ByteBuffer cast(byte[] image, Proposal proposal, List<Approval> approvals) {
    var evidence = proof(approvals, voters, Approval::bytes);
    return call(propose(CAST, image, proposal, evidence.length).put(evidence));
  }

  private ByteBuffer propose(byte operation, byte[] image, Proposal proposal, int extra) {
    var name = proposal.value();
    var request = request(operation, image, Long.BYTES + Integer.BYTES + name.length + extra);
    return request.putLong(proposal.round()).putInt(name.length).put(name);
  }

  static byte[] pack(List<Vote> votes) {
    var evidence = proof(votes, 64, Vote::bytes);
    return rest(call(ByteBuffer.allocate(1 + evidence.length).put(PACK).put(evidence)));
  }

  private static <T> byte[] proof(List<T> messages, int limit, Function<T, byte[]> encode) {
    int count = messages.size();
    if (count < 1 || count > limit) {
      throw new RefusalException(Reason.INVALID_EVIDENCE);
    }

    // Each message constructor checks its length. Even 64 full reports fit in 1.7 MB.
    var parts = new byte[count][];
    @Var int size = 1 + count * Integer.BYTES;
    for (int i = 0; i < count; i++) {
      parts[i] = encode.apply(messages.get(i));
      size += parts[i].length;
    }

    var proof = ByteBuffer.allocate(size).put((byte) count);
    for (var part : parts) {
      proof.putInt(part.length).put(part);
    }
    return proof.array();
  }

  static byte[] rest(ByteBuffer reply) {
    var bytes = new byte[reply.remaining()];
    reply.get(bytes);
    return bytes;
  }

  private static ByteBuffer call(ByteBuffer request) {
    // A packed receipt can be larger than the longest disk and report together.
    int capacity =
        request.get(0) == PACK
            ? Certificate.MAX_BYTES
            : Integer.BYTES + Identity.MAX_IMAGE_BYTES + Report.MAX_TEXT_BYTES;
    var reply = NativeHandle.voterAction(request.flip(), 1 + capacity);
    return switch (reply.get()) {
      case 0 -> reply;
      case 1 -> throw new IllegalArgumentException("Invalid BPCon request");
      case 2 -> throw new IllegalStateException("Invalid BPCon image");
      case 3 -> throw new RefusalException(Reason.INVALID_EVIDENCE);
      case 4 -> throw new RefusalException(Reason.NOT_ALLOWED);
      default -> throw new IllegalStateException("BPCon voter unavailable");
    };
  }
}
