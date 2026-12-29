package org.quorumkit.registry;

import java.io.IOException;
import java.time.Duration;
import java.util.concurrent.TimeoutException;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.paxos.Client;
import org.quorumkit.paxos.InterruptedOrderException;
import org.quorumkit.raft.InterruptedWriteException;
import org.quorumkit.raft.Operations;
import org.quorumkit.raft.RequestTimeoutException;
import org.quorumkit.registry.Checkout.Book;
import org.quorumkit.registry.Checkout.Sign;
import org.quorumkit.registry.Checkout.Submit;
import org.quorumkit.registry.Till.Request;
import org.quorumkit.registry.Till.Result;

/// Can the same ticket go to Raft or Paxos? Bind it to one fee book. Both protocols can lose the
/// answer after admitting the request. Tell the caller when the fee may have gone through.
@NullMarked
public final class Cashiers {
  private Cashiers() {}

  /// The cashier took the request. Retry with the original ticket to recover its result.
  @NullMarked
  public static final class ChargeUnknownException extends IOException {
    private static final long serialVersionUID = 1L;

    ChargeUnknownException(Throwable cause) {
      super("The fund may already be down a dollar", cause);
    }
  }

  /// The caller stopped waiting after submission. The charge can still complete.
  @NullMarked
  public static final class InterruptedChargeException extends InterruptedException {
    private static final long serialVersionUID = 1L;

    InterruptedChargeException(InterruptedException cause) {
      super("Applicant left after filing");
      initCause(cause);
    }
  }

  public static Book fees(Client<Till, Request, Result> client) {
    return bind(client.group().group(), client::submit);
  }

  public static Book fees(Operations<Till, Request, Result> replica) {
    return bind(replica.group(), replica::submit);
  }

  private static Book bind(String group, Submit submit) {
    return new Book(
        group,
        (request, time) -> {
          try {
            return submit.submit(request, milliseconds(time));
          } catch (org.quorumkit.paxos.OutcomeUnknownException
              | org.quorumkit.raft.OutcomeUnknownException lost) {
            throw new ChargeUnknownException(lost);
          } catch (InterruptedOrderException | InterruptedWriteException interrupted) {
            throw new InterruptedChargeException(interrupted);
          } catch (RequestTimeoutException expired) {
            throw timeout(expired);
          }
        });
  }

  public static Sign sign(Operations<String, String, String> replica) {
    return time -> read(replica, time);
  }

  static <S> S read(Operations<S, ?, ?> replica, Duration time)
      throws TimeoutException, InterruptedException {
    try {
      return replica.readWithQuorum(milliseconds(time));
    } catch (RequestTimeoutException expired) {
      throw timeout(expired);
    }
  }

  // Raft measures time in whole milliseconds. Rounding up could spend the printer's time.
  private static Duration milliseconds(Duration time) throws TimeoutException {
    long left = time.toMillis();
    if (left <= 0) {
      throw new TimeoutException("Less than one millisecond left");
    }
    return Duration.ofMillis(left);
  }

  private static TimeoutException timeout(RequestTimeoutException expired) {
    var timeout = new TimeoutException("Raft deadline passed");
    timeout.initCause(expired);
    return timeout;
  }
}
