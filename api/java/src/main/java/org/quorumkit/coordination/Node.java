package org.quorumkit.coordination;

import java.time.Duration;
import java.util.Base64;
import java.util.List;
import java.util.NoSuchElementException;
import java.util.Objects;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.coordination.Tree.Edit;
import org.quorumkit.coordination.Tree.Kind;
import org.quorumkit.coordination.Tree.Result;
import org.quorumkit.machine.Codec;

/// A typed path in one session. Store the codec with the handle so every comparison and observation
/// uses the same byte format. Create parents first. An ephemeral node lives until deletion, session
/// close or expiry and cannot have children.
///
/// A failed comparison returns `false`. If a write loses its reply, check [Session#state()] and use
/// [Session#resume()] to recover a pending result before starting another write.
///
/// @param <T> type stored at the path
@NullMarked
public final class Node<T> {
  /// Choose who removes the child and whether the service appends a sequence number.
  public enum Mode {
    /// Keep the named child until a client deletes it.
    PERSISTENT,
    /// Remove the named child when its session ends.
    EPHEMERAL,
    /// Append a sequence number and keep the child until deletion.
    PERSISTENT_SEQUENTIAL,
    /// Append a sequence number and remove the child when its session ends.
    EPHEMERAL_SEQUENTIAL
  }

  final Session session;
  private final String path;
  private final Codec<T> codec;

  Node(Session session, String path, Codec<T> codec) {
    Tree.validate(path);
    this.session = session;
    this.path = path;
    this.codec = Objects.requireNonNull(codec);
  }

  /// {@return the absolute path, even before the node is created}
  public String path() {
    return path;
  }

  private String encode(T value) {
    return Base64.getEncoder().encodeToString(codec.encode(value));
  }

  Edit createEdit(T value, Mode mode) {
    return new Edit(
        Kind.CREATE,
        path,
        encode(value),
        Optional.empty(),
        mode == Mode.EPHEMERAL || mode == Mode.EPHEMERAL_SEQUENTIAL,
        mode == Mode.PERSISTENT_SEQUENTIAL || mode == Mode.EPHEMERAL_SEQUENTIAL);
  }

  Edit compare(Kind kind, Version expected, Optional<T> value) {
    if (!path.equals(expected.path())) {
      throw new IllegalArgumentException("Version belongs to another node");
    }

    return new Edit(
        kind,
        path,
        value.map(this::encode).orElse(""),
        Optional.of(expected),
        /* ephemeral= */ false,
        /* sequential= */ false);
  }

  /// Create a persistent node under an existing parent.
  ///
  /// @param value initial contents of the node
  /// @return `true` on creation, `false` if the path exists or its parent cannot accept a child
  /// @throws InterruptedException if interrupted while waiting for the creation receipt
  public boolean create(T value) throws InterruptedException {
    return session.transaction().create(this, value).commit();
  }

  /// Replace the value only if the path still has the version you read.
  ///
  /// @param expectedVersion version from an earlier read of this path
  /// @param newValue replacement to store if the version matches
  /// @return `true` if the write committed, `false` if the node disappeared or changed
  /// @throws IllegalArgumentException if the version belongs to another path
  /// @throws InterruptedException if interrupted while waiting for the write receipt
  public boolean compareAndSet(Version expectedVersion, T newValue) throws InterruptedException {
    return session.transaction().set(this, expectedVersion, newValue).commit();
  }

  /// Delete a leaf only if its version matches.
  ///
  /// @param expectedVersion version that identifies the leaf to remove
  /// @return `true` on deletion, `false` if the node is missing, has changed or has children
  /// @throws IllegalArgumentException if the version belongs to another path
  /// @throws InterruptedException if interrupted while waiting for the deletion receipt
  public boolean delete(Version expectedVersion) throws InterruptedException {
    return session.transaction().delete(this, expectedVersion).commit();
  }

  /// Describe a child without creating it or contacting the service.
  ///
  /// @param childName a single path component
  /// @return a handle that uses the same session and codec
  /// @throws IllegalArgumentException if the name is empty or contains a slash or a zero character
  public Node<T> child(String childName) {
    if (childName.isEmpty() || childName.contains("/")) {
      throw new IllegalArgumentException("Expected one child name");
    }

    return session.node(Tree.child(path, childName), codec);
  }

  /// Create a child of this node. In a sequential mode the service appends the creation revision as
  /// 20 decimal digits. Children with the same prefix sort in creation order.
  ///
  /// @param namePrefix child name before any sequence number
  /// @param value initial contents of the child
  /// @param mode lifetime and naming rule for the child
  /// @return a handle for the actual path recorded in the receipt
  /// @throws IllegalArgumentException if the prefix is invalid as a child name
  /// @throws IllegalStateException if the path is taken or this node cannot accept a child
  /// @throws InterruptedException if interrupted while waiting for the creation receipt
  public Node<T> createChild(String namePrefix, T value, Mode mode) throws InterruptedException {
    var created =
        createChildVersion(
            namePrefix, value, mode, session.deadline(Session.DEFAULT_REQUEST_TIMEOUT));
    return session.node(created.path(), codec);
  }

  Version createChildVersion(String prefix, T value, Mode mode, Deadline deadline)
      throws InterruptedException {
    var reply = session.mutate(List.of(child(prefix).createEdit(value, mode)), deadline);
    if (reply.result() != Result.OK) {
      throw new IllegalStateException("Cannot create " + reply.path());
    }

    // A second read could pick up a replacement at the same path.
    return new Version(reply.path(), reply.revision(), reply.revision());
  }

  /// Read the value and its version together. Use [#readIfPresent()] when absence is an ordinary
  /// result.
  ///
  /// @return the decoded value and version from one quorum read
  /// @throws NoSuchElementException if the path is missing
  /// @throws InterruptedException if interrupted during the read
  public Versioned<T> read() throws InterruptedException {
    return readIfPresent().orElseThrow(() -> new NoSuchElementException(path));
  }

  /// Check the path with a quorum.
  ///
  /// @return the value and version, or empty if the path is missing
  /// @throws InterruptedException if interrupted during the read
  public Optional<Versioned<T>> readIfPresent() throws InterruptedException {
    return observe(-1, Session.DEFAULT_REQUEST_TIMEOUT).current();
  }

  /// List full child paths in lexical order.
  ///
  /// @return an immutable list of immediate children, empty for a leaf or missing node
  /// @throws InterruptedException if interrupted while reading the child list
  public List<String> childPaths() throws InterruptedException {
    return session.observe(path, -1, Session.DEFAULT_REQUEST_TIMEOUT).childPaths();
  }

  /// Start observing the value and child paths on the first call to [Watch#next].
  ///
  /// @return a new watch with its own position in the tree's revision history
  public Watch<T> watch() {
    return new Watch<>(this);
  }

  Watch.Observation<T> observe(long after, Duration timeout) throws InterruptedException {
    var reply = session.observe(path, after, timeout);
    var current =
        reply
            .value()
            .map(value ->
                new Versioned<>(
                    codec.decode(Base64.getDecoder().decode(value.data())), value.version()));
    return new Watch.Observation<>(reply.revision(), current, reply.childPaths());
  }
}
