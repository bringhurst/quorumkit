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

  public long add(long delta) throws InterruptedException {
    while (true) {
      var current = node.find();
      if (current.isEmpty()) {
        if (node.create(delta)) {
          return delta;
        }

        if (node.find().isEmpty()) {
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
