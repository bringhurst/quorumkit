package org.quorumkit.coordination;

import org.jspecify.annotations.NullMarked;

/// A shared long. The first addition creates the value. Later additions compare the observed
/// version and retry only a known conflict. The parent directory must exist.
@NullMarked
public final class Counter {
  private final Node<Long> node;

  Counter(Node<Long> node) {
    this.node = node;
  }

  /// Add the signed delta and return the new total. A missing counter starts at zero.
  ///
  /// @param delta amount to add, which can be negative
  /// @return the total at the successful write, even if another writer has since updated it
  /// @throws ArithmeticException if the sum would overflow a signed long
  /// @throws IllegalStateException if the parent is missing or the session cannot write
  /// @throws InterruptedException if interrupted during a read or write. Check the session before
  ///   retrying.
  public long addAndGet(long delta) throws InterruptedException {
    while (true) {
      var current = node.readIfPresent();
      if (current.isEmpty()) {
        if (node.create(delta)) {
          return delta;
        }

        if (node.readIfPresent().isEmpty()) {
          throw new IllegalStateException("Check the counter parent");
        }

        continue;
      }

      long next = Math.addExact(current.get().value(), delta);
      if (node.compareAndSet(current.get().version(), next)) {
        return next;
      }
    }
  }
}
