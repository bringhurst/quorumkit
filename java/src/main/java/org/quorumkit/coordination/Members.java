package org.quorumkit.coordination;

import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.coordination.Node.Mode;
import org.quorumkit.raft.Codec;

/// Reserve one directory for registrations. Every member occupies an ephemeral child. The sequence
/// in its name orders registrations by creation, even across leader changes.
@NullMarked
public final class Members<T> {
  private final Session session;
  private final Node<String> directory;
  private final Codec<T> codec;

  Members(Session session, String path, Codec<T> codec) {
    this.session = session;
    this.directory = session.node(path, Codec.utf8());
    this.codec = codec;
  }

  /// Create the directory if its parent exists. A lost ticket reply leaves a possible queue entry
  /// with no handle. Close the session in that case so the service removes the entry.
  public Registration register(T memberValue) throws InterruptedException {
    return register(memberValue, session.deadline(Session.DEFAULT_REQUEST_TIMEOUT));
  }

  Registration register(T value, Deadline deadline) throws InterruptedException {
    if (directory.observe(-1, deadline.remaining()).current().isEmpty()) {
      session.mutate(List.of(directory.createEdit("", Mode.PERSISTENT)), deadline);
    }

    var parent = session.node(directory.path(), codec);
    try {
      var created =
          parent.createChildVersion("member-", value, Mode.EPHEMERAL_SEQUENTIAL, deadline);
      return new Registration(session.node(created.path(), codec), created);
    } catch (RuntimeException | InterruptedException failure) {
      if (session.state() == Session.State.SUSPENDED) {
        session.abandon(failure);
      }

      throw failure;
    }
  }

  /// List handles in creation order. A member can leave before the caller reads its value.
  public List<Node<T>> list() throws InterruptedException {
    return list(session.deadline(Session.DEFAULT_REQUEST_TIMEOUT));
  }

  List<Node<T>> list(Deadline deadline) throws InterruptedException {
    var paths = session.observe(directory.path(), -1, deadline.remaining()).childPaths();
    return paths.stream().map(path -> session.node(path, codec)).toList();
  }
}
