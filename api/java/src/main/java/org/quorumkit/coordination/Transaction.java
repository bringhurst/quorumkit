package org.quorumkit.coordination;

import com.google.errorprone.annotations.CanIgnoreReturnValue;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.coordination.Tree.Edit;
import org.quorumkit.coordination.Tree.Kind;
import org.quorumkit.coordination.Tree.Result;

/// Commit related changes in one log entry. A concurrent rename or a duplicate request leaves both
/// paths untouched and returns false.
///
/// ```
/// var name = alice.node("/name", Codec.utf8());
/// var receipt = alice.node("/receipt-7", Codec.utf8());
/// var before = name.read();
///
/// // If request 7 already has a receipt, creating it again fails both edits.
/// boolean corrected =
///     alice.transaction().set(name, before.version(), "Steve").create(receipt, "Steve").commit();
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
  ///
  /// @param <T> type of the initial value
  /// @param node handle for the new path
  /// @param value contents to encode now
  /// @return this transaction with the creation appended
  /// @throws IllegalArgumentException if the node belongs to another session
  @CanIgnoreReturnValue
  public <T> Transaction create(Node<T> node, T value) {
    return append(node, node.createEdit(value, Node.Mode.PERSISTENT));
  }

  /// Replace a value if its version still matches at commit.
  ///
  /// @param <T> type of the replacement value
  /// @param node handle for the path to update
  /// @param expectedVersion version required at this step
  /// @param newValue contents to encode now
  /// @return this transaction with the write appended
  /// @throws IllegalArgumentException if the node belongs to another session or the version names
  ///   another path
  @CanIgnoreReturnValue
  public <T> Transaction set(Node<T> node, Version expectedVersion, T newValue) {
    return append(node, node.compare(Kind.SET, expectedVersion, Optional.of(newValue)));
  }

  /// Require a matching version without changing the node.
  ///
  /// @param node handle for the path to check
  /// @param expectedVersion version required at this step
  /// @return this transaction with the check appended
  /// @throws IllegalArgumentException if the node belongs to another session or the version names
  ///   another path
  @CanIgnoreReturnValue
  public Transaction checkVersion(Node<?> node, Version expectedVersion) {
    return append(node, node.compare(Kind.CHECK, expectedVersion, Optional.empty()));
  }

  /// Delete a leaf if its version still matches at commit.
  ///
  /// @param node handle for the leaf to remove
  /// @param expectedVersion version required at this step
  /// @return this transaction with the deletion appended
  /// @throws IllegalArgumentException if the node belongs to another session or the version names
  ///   another path
  @CanIgnoreReturnValue
  public Transaction delete(Node<?> node, Version expectedVersion) {
    return append(node, node.compare(Kind.DELETE, expectedVersion, Optional.empty()));
  }

  /// Apply the edits in order. A check sees the effects of earlier edits in this transaction. A
  /// conflict leaves every path untouched.
  ///
  /// @return `true` if every step succeeded, `false` on the first conflict
  /// @throws IllegalStateException if the session cannot issue a new mutation
  /// @throws InterruptedException if interrupted while waiting. Use [Session#resume()] for a
  ///   suspended transaction.
  public boolean commit() throws InterruptedException {
    return session.mutate(edits).result() == Result.OK;
  }
}
