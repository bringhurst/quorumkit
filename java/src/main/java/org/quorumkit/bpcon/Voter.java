package org.quorumkit.bpcon;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.security.GeneralSecurityException;
import java.util.Arrays;
import java.util.List;
import java.util.Objects;
import java.util.function.BiPredicate;
import java.util.function.Supplier;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.bpcon.RefusalException.Reason;

/// Can D vote for Steve after approving Shirley? Show D the matching approvals from A, B and C. D
/// saves its vote for Steve before signing. Its next report will mention both names. See Lamport,
/// *Byzantizing Paxos by Refinement*, sections 5 and 6.1.
///
/// One thread owns the voter. A failed save may have reached disk. After a storage, proposal check
/// or signing failure, close the voter and reopen the latest image. Use a higher ballot to recover
/// a lost answer. Keep the identity and customer records available until close.
@NullMarked
public final class Voter implements AutoCloseable {
  /// Local records. Zero marks an empty column. Compare ballots as unsigned numbers.
  ///
  /// @param floor lowest ballot still open for a vote
  /// @param lastApproval latest approval ballot
  /// @param lastVote latest vote ballot
  /// @param approvalCount number of distinct names approved
  public record Status(long floor, long lastApproval, long lastVote, int approvalCount) {}

  private final Thread owner = Thread.currentThread();
  private final Drawing drawing;
  private final Identity identity;
  private final BiPredicate<Drawing, Proposal> proposed;
  private final NativeVoter voter;
  private byte[] image;
  private boolean busy;
  private boolean stopped;
  private boolean closed;

  /// Start a new signing identity with an empty disk. Authenticate each customer's order for this
  /// drawing. Admit at most 16 distinct names across all ballots.
  ///
  /// @param drawing trusted drawing
  /// @param identity enrolled signing keys and their disk
  /// @param proposed check the exact command against authenticated customer orders
  /// @return the voter after its first save
  /// @throws IOException if the disk already has an image or a disk operation fails
  public static Voter create(
      Drawing drawing, Identity identity, BiPredicate<Drawing, Proposal> proposed)
      throws IOException {
    return new Voter(drawing, identity, proposed, /* create= */ true);
  }

  /// Recover the same voter. Keep the voter offline if the latest image is in doubt.
  ///
  /// @param drawing the original drawing
  /// @param identity the same signing keys and the latest disk
  /// @param proposed check the exact command against authenticated customer orders
  /// @return the voter after checking the disk against the drawing and seat
  /// @throws IOException if the image is missing or unreadable
  /// @throws IllegalStateException if the native voter rejects the image
  public static Voter reopen(
      Drawing drawing, Identity identity, BiPredicate<Drawing, Proposal> proposed)
      throws IOException {
    return new Voter(drawing, identity, proposed, /* create= */ false);
  }

  private Voter(
      Drawing drawing, Identity identity, BiPredicate<Drawing, Proposal> proposed, boolean create)
      throws IOException {
    this.drawing = drawing;
    this.identity = identity;
    this.proposed = Objects.requireNonNull(proposed);

    int peer = identity.acquire(drawing);
    try {
      voter = new NativeVoter(drawing, peer);
      var saved = identity.load();
      if (create) {
        if (saved.isPresent()) {
          throw new IOException("BPCon voter already has an image");
        }

        image = voter.create();
        identity.save(image.clone());
      } else {
        var bytes = saved.orElseThrow(() -> new IOException("Missing BPCon image"));
        if (bytes.length == 0 || bytes.length > Identity.MAX_IMAGE_BYTES) {
          throw new IOException("Invalid BPCon image size");
        }

        image = bytes.clone();
        voter.status(image);
      }
    } catch (IOException | RuntimeException | Error failure) {
      identity.release();
      throw failure;
    }
  }

  /// {@return the ballot and approval counts on the local disk}
  public Status status() {
    checkOpen();
    return voter.status(image);
  }

  /// Promise a higher ballot and report the last vote and approvals.
  ///
  /// @param round nonzero unsigned ballot
  /// @return the signed report
  /// @throws RefusalException if the ballot is stale
  /// @throws IOException if saving failed
  /// @throws GeneralSecurityException if signing failed
  public Report prepare(long round) throws IOException, GeneralSecurityException {
    return new Report(publish(() -> voter.prepare(image, round)));
  }

  /// Check permission to approve a name. A blank vote quorum can clear several names. Only a
  /// customer order for this drawing can pass the shop's proposal check.
  ///
  /// @param proposal ballot and exact command
  /// @param prior zero for blank votes (BP3a) or an earlier ballot (BP3c)
  /// @param reports signed promise reports from distinct voters
  /// @return the signed approval
  /// @throws RefusalException if the evidence, ballot or customer order fails a check
  /// @throws IOException if saving failed
  /// @throws GeneralSecurityException if signing failed
  public Approval approve(Proposal proposal, long prior, List<Report> reports)
      throws IOException, GeneralSecurityException {
    var signed =
        publish(() -> {
          var save = voter.approve(image, proposal, prior, reports);

          stopped = true;
          boolean offered = proposed.test(drawing, proposal);
          stopped = false;
          if (!offered) {
            throw new RefusalException(Reason.NOT_PROPOSED);
          }
          return save;
        });

    // The receiver rebuilds the common body. Send the seat and both signatures.
    return new Approval(Arrays.copyOfRange(signed, signed.length - Approval.BYTES, signed.length));
  }

  /// Vote after checking a quorum of matching approvals.
  ///
  /// @param proposal ballot and exact command
  /// @param approvals signatures in increasing voter order
  /// @return the signed vote
  /// @throws RefusalException if the approvals or ballot fail a check
  /// @throws IOException if saving failed
  /// @throws GeneralSecurityException if signing failed
  public Vote cast(Proposal proposal, List<Approval> approvals)
      throws IOException, GeneralSecurityException {
    return new Vote(publish(() -> voter.cast(image, proposal, approvals)));
  }

  private byte[] publish(Supplier<ByteBuffer> stage) throws IOException, GeneralSecurityException {
    checkOpen();
    busy = true;
    try {
      var save = stage.get();
      var next = new byte[save.getInt()];
      save.get(next);
      var text = NativeVoter.rest(save);

      stopped = true;
      identity.save(next.clone());
      image = next;

      var signature = identity.sign(text.clone());
      if (signature.length != Identity.SIGNATURE_BYTES) {
        throw new GeneralSecurityException("Expected Ed25519 and ML-DSA-65 signatures");
      }

      var signed =
          ByteBuffer.allocate(text.length + signature.length).put(text).put(signature).array();
      stopped = false;
      return signed;
    } finally {
      busy = false;
    }
  }

  private void checkOpen() {
    checkOwner();
    if (closed || stopped) {
      throw new IllegalStateException("Reopen the BPCon voter");
    }
  }

  private void checkOwner() {
    if (owner != Thread.currentThread() || busy) {
      throw new IllegalStateException("BPCon voter busy or on another thread");
    }
  }

  /// Release the identity on the opening thread. The host owns the signing keys and disk.
  @Override
  public void close() {
    checkOwner();
    if (!closed) {
      closed = true;
      identity.release();
    }
  }
}
