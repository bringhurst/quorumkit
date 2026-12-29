package org.quorumkit.bpcon;

import com.google.errorprone.annotations.Var;
import java.io.IOException;
import java.time.Duration;
import java.util.EnumMap;
import java.util.List;
import java.util.Objects;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorCompletionService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.bpcon.VerificationException.Reason;

/// Can Alice get a receipt when B has gone home? Any cashier can forward the votes. Ask each once
/// and verify the replies against the drawing Alice entered. One good receipt establishes the
/// winner. See Lamport, *Byzantizing Paxos by Refinement*, §6.1.
///
/// The client borrows the cashiers and verifier. Share a client only if both can serve concurrent
/// callers. A lookup starts no ballot and makes no change to the drawing.
///
/// @param <T> the application's immutable command type
@NullMarked
public final class Client<T> {
  /// One route to a copy of the receipt. A cashier can send untrusted bytes or stay silent.
  @FunctionalInterface
  @NullMarked
  public interface Cashier {
    /// Fetch an existing receipt on a virtual thread. Honor interruption and the remaining time.
    /// Limit the reply to [Certificate#MAX_BYTES] before buffering it.
    ///
    /// @param drawing the drawing the caller entered
    /// @param remaining time left for this lookup
    /// @return a copy of the untrusted receipt
    /// @throws IOException if no receipt is available or the transport fails
    /// @throws InterruptedException if the lookup ends early
    /// @throws TimeoutException if the cashier runs out of time
    Certificate fetch(Drawing drawing, Duration remaining)
        throws IOException, InterruptedException, TimeoutException;
  }

  private final Verifier<T> verifier;
  private final List<Cashier> cashiers;

  /// Copy the routes in this list. The trusted voter roster comes from the drawing on each call.
  ///
  /// @param verifier the same verifier used for offline receipts
  /// @param cashiers one to 64 routes to try in parallel
  public Client(Verifier<T> verifier, List<Cashier> cashiers) {
    this.verifier = Objects.requireNonNull(verifier);
    this.cashiers = List.copyOf(cashiers);
    if (this.cashiers.isEmpty() || this.cashiers.size() > 64) {
      throw new IllegalArgumentException("Choose one to 64 BPCon cashiers");
    }
  }

  /// Ask all cashiers under one deadline. Verify replies on the calling thread in arrival order.
  /// Give the codec time to finish and check the clock again before returning a decision. Interrupt
  /// outstanding requests on exit. A timeout leaves the winner unknown. Retry with the same
  /// drawing.
  ///
  /// @param drawing trusted group, configuration, keys and slot
  /// @param timeout time for the whole lookup, in the range of [Duration#toNanos()]
  /// @return the first decision that passes verification
  /// @throws NoDecisionException if every route failed or returned invalid evidence
  /// @throws VerificationException if the drawing, verifier or codec failed
  /// @throws InterruptedException if the caller was interrupted
  /// @throws TimeoutException if time ran out
  public VerifiedDecision<T> lookup(Drawing drawing, Duration timeout)
      throws NoDecisionException, InterruptedException, TimeoutException {
    Objects.requireNonNull(drawing);
    if (!timeout.isPositive()) {
      throw new TimeoutException("No time left for a BPCon lookup");
    }

    long deadline = System.nanoTime() + timeout.toNanos();
    var workers = Executors.newVirtualThreadPerTaskExecutor();
    try {
      var replies = new ExecutorCompletionService<Certificate>(workers);
      for (var cashier : cashiers) {
        remaining(deadline);
        replies.submit(() -> cashier.fetch(drawing, Duration.ofNanos(remaining(deadline))));
      }

      return firstVerified(drawing, deadline, replies);
    } catch (InterruptedException interrupted) {
      Thread.currentThread().interrupt();
      throw interrupted;
    } finally {
      // Only this lookup owns these threads. A silent route must not delay a good receipt.
      workers.shutdownNow();
    }
  }

  private VerifiedDecision<T> firstVerified(
      Drawing drawing, long deadline, ExecutorCompletionService<Certificate> replies)
      throws NoDecisionException, InterruptedException, TimeoutException {
    @Var int unavailable = 0;
    var rejected = new EnumMap<Reason, Integer>(Reason.class);
    for (int i = 0; i < cashiers.size(); i++) {
      var reply = replies.poll(remaining(deadline), TimeUnit.NANOSECONDS);
      if (reply == null) {
        throw new TimeoutException("Waiting for a BPCon receipt");
      }

      try {
        remaining(deadline);
        var decision = verifier.verify(drawing, reply.get());
        remaining(deadline);
        return decision;
      } catch (ExecutionException failure) {
        // A transport failure belongs to one route. Keep programming errors visible.
        switch (failure.getCause()) {
          case IOException _, TimeoutException _, InterruptedException _ -> unavailable++;
          case Error error -> throw error;
          case RuntimeException error -> throw error;
          case null, default -> throw new IllegalStateException(failure);
        }
      } catch (VerificationException failure) {
        switch (failure.reason()) {
          case INVALID_DRAWING, UNAVAILABLE, INVALID_VALUE -> throw failure;
          case MALFORMED, WRONG_STATEMENT, BAD_SIGNERS, BAD_SIGNATURE ->
              rejected.merge(failure.reason(), 1, Integer::sum);
        }
      }
    }

    remaining(deadline);
    throw new NoDecisionException(unavailable, rejected);
  }

  private static long remaining(long deadline) throws TimeoutException, InterruptedException {
    if (Thread.currentThread().isInterrupted()) {
      throw new InterruptedException("BPCon lookup interrupted");
    }

    long nanos = deadline - System.nanoTime();
    if (nanos <= 0) {
      throw new TimeoutException("BPCon lookup expired");
    }
    return nanos;
  }
}
