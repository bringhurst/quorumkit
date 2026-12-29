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
import org.quorumkit.registry.Till.Order;
import org.quorumkit.registry.Till.Result;

/// Which parts of a sale can the shop change? Bind a book to the actual destination and translate
/// the two ways a customer can lose a receipt. The shop can borrow either cashier for one call.
@NullMarked
public final class Cashiers {
  private Cashiers() {}

  /// The cashier took the order. Retry with the original ticket to recover its result.
  @NullMarked
  public static final class SaleUnknownException extends IOException {
    private static final long serialVersionUID = 1L;

    SaleUnknownException(Throwable cause) {
      super("The club may already owe a dollar", cause);
    }
  }

  /// The caller stopped waiting after submission. The sale can still complete.
  @NullMarked
  public static final class InterruptedSaleException extends InterruptedException {
    private static final long serialVersionUID = 1L;

    InterruptedSaleException(InterruptedException cause) {
      super("Customer left after ordering");
      initCause(cause);
    }
  }

  public static Book orders(Client<Till, Order, Result> client) {
    return bind(client.group().group(), client::submit);
  }

  public static Book orders(Operations<Till, Order, Result> replica) {
    return bind(replica.group(), replica::submit);
  }

  private static Book bind(String group, Submit submit) {
    return new Book(
        group,
        (order, time) -> {
          try {
            return submit.submit(order, milliseconds(time));
          } catch (org.quorumkit.paxos.OutcomeUnknownException
              | org.quorumkit.raft.OutcomeUnknownException lost) {
            throw new SaleUnknownException(lost);
          } catch (InterruptedOrderException | InterruptedWriteException interrupted) {
            throw new InterruptedSaleException(interrupted);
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
