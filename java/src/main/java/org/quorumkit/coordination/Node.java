package org.quorumkit.coordination;

import com.google.errorprone.annotations.InlineMe;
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
import org.quorumkit.raft.Codec;

/// A typed path in one session. Store the codec with the handle so every comparison and observation
/// uses the same byte format. Create parents first. An ephemeral node lives until deletion, session
/// close or expiry and cannot have children.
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

  /// The absolute path, even if the node has yet to be created.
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

  /// Return false if the path already exists or its parent cannot accept a child.
  public boolean create(T value) throws InterruptedException {
    return session.transaction().create(this, value).commit();
  }

  /// Replace the value only if the path still has the version you read.
  public boolean compareAndSet(Version expectedVersion, T newValue) throws InterruptedException {
    return session.transaction().set(this, expectedVersion, newValue).commit();
  }

  /// Delete a leaf only if its version matches.
  public boolean delete(Version expectedVersion) throws InterruptedException {
    return session.transaction().delete(this, expectedVersion).commit();
  }

  /// Describe a child without creating it or contacting the service.
  public Node<T> child(String childName) {
    if (childName.isEmpty() || childName.contains("/")) {
      throw new IllegalArgumentException("Expected one child name");
    }

    return session.node(Tree.child(path, childName), codec);
  }

  /// A sequential create returns the actual path chosen by the replicated transition.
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

  /// Read the value and its version together. A missing path throws [NoSuchElementException].
  public Versioned<T> read() throws InterruptedException {
    return readIfPresent().orElseThrow(() -> new NoSuchElementException(path));
  }

  /// Return an empty result when the path is missing.
  public Optional<Versioned<T>> readIfPresent() throws InterruptedException {
    return observe(-1, Session.DEFAULT_REQUEST_TIMEOUT).current();
  }

  /// @deprecated Use [#readIfPresent()].
  @InlineMe(replacement = "this.readIfPresent()")
  @Deprecated
  public Optional<Versioned<T>> find() throws InterruptedException {
    return readIfPresent();
  }

  /// List full child paths in lexical order.
  public List<String> childPaths() throws InterruptedException {
    return session.observe(path, -1, Session.DEFAULT_REQUEST_TIMEOUT).childPaths();
  }

  /// @deprecated Use [#childPaths()].
  @InlineMe(replacement = "this.childPaths()")
  @Deprecated
  public List<String> children() throws InterruptedException {
    return childPaths();
  }

  /// Start observing the value and child paths on the first call to [Watch#next].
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
