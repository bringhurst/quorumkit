package org.quorumkit.coordination;

import com.google.errorprone.annotations.CanIgnoreReturnValue;
import com.google.errorprone.annotations.InlineMe;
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
/// var previousName = moonName.read();
///
/// // The receipt path is unique to Ada's order. Reusing it cancels both edits.
/// boolean sold =
///     shopSession
///         .transaction()
///         .set(moonName, previousName.version(), "Steve")
///         .create(adaReceipt, "Steve")
///         .commit();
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

  /// Create a persistent node if its path is free.
  @CanIgnoreReturnValue
  public <T> Transaction create(Node<T> node, T value) {
    return append(node, node.createEdit(value, Node.Mode.PERSISTENT));
  }

  /// Replace a value if its version still matches at commit.
  @CanIgnoreReturnValue
  public <T> Transaction set(Node<T> node, Version expectedVersion, T newValue) {
    return append(node, node.compare(Kind.SET, expectedVersion, Optional.of(newValue)));
  }

  /// Require a matching version without changing the node.
  @CanIgnoreReturnValue
  public Transaction checkVersion(Node<?> node, Version expectedVersion) {
    return append(node, node.compare(Kind.CHECK, expectedVersion, Optional.empty()));
  }

  /// @deprecated Use [#checkVersion].
  @InlineMe(replacement = "this.checkVersion(node, expectedVersion)")
  @Deprecated
  @CanIgnoreReturnValue
  public Transaction check(Node<?> node, Version expectedVersion) {
    return checkVersion(node, expectedVersion);
  }

  /// Delete a leaf if its version still matches at commit.
  @CanIgnoreReturnValue
  public Transaction delete(Node<?> node, Version expectedVersion) {
    return append(node, node.compare(Kind.DELETE, expectedVersion, Optional.empty()));
  }

  /// Apply the edits together. A conflict returns false and leaves every path untouched.
  public boolean commit() throws InterruptedException {
    return session.mutate(edits).result() == Result.OK;
  }
}
