package org.quorumkit.coordination;

import com.google.errorprone.annotations.CanIgnoreReturnValue;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.coordination.Tree.Edit;
import org.quorumkit.coordination.Tree.Kind;
import org.quorumkit.coordination.Tree.Result;

/// Commit related changes in one log entry. A concurrent rename or a duplicate order leaves both
/// paths untouched and returns false.
///
/// ```
/// var before = name.read();
/// boolean saved = shop.transaction()
///     .set(name, before.version(), "Steve")
///     .create(receipt, "Steve")
///     .commit();
/// ```
@NullMarked
public final class Transaction {
  private final Session session;
  private final List<Edit> edits = new ArrayList<>();

  Transaction(Session session) {
    this.session = session;
  }

  @CanIgnoreReturnValue
  private Transaction append(Node<?> node, Edit edit) {
    if (node.session != session) {
      throw new IllegalArgumentException("Node belongs to a different session");
    }
    edits.add(edit);
    return this;
  }

  @CanIgnoreReturnValue
  public <T> Transaction create(Node<T> node, T value) {
    return append(node, node.createEdit(value, Node.Mode.PERSISTENT));
  }

  @CanIgnoreReturnValue
  public <T> Transaction set(Node<T> node, Version expected, T value) {
    return append(node, node.compare(Kind.SET, expected, Optional.of(value)));
  }

  @CanIgnoreReturnValue
  public Transaction check(Node<?> node, Version expected) {
    return append(node, node.compare(Kind.CHECK, expected, Optional.empty()));
  }

  @CanIgnoreReturnValue
  public Transaction delete(Node<?> node, Version expected) {
    return append(node, node.compare(Kind.DELETE, expected, Optional.empty()));
  }

  public boolean commit() throws InterruptedException {
    return session.mutate(edits).result() == Result.OK;
  }
}
