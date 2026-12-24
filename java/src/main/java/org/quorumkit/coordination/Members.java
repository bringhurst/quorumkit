package org.quorumkit.coordination;

import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.Codec;
import org.quorumkit.coordination.Node.Mode;

/// Reserve one directory for registrations. Every member occupies an ephemeral child. The
/// sequence in its name orders registrations by creation, even across leader changes.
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

  /// Create the directory if its parent exists. A lost ticket reply leaves a possible queue
  /// entry with no handle. Close the session in that case so the service removes the entry.
  public Registration register(T value) throws InterruptedException {
    if (directory.find().isEmpty()) {
      directory.create("");
    }

    var parent = session.node(directory.path(), codec);
    try {
      var created = parent.createChildVersion("member-", value, Mode.EPHEMERAL_SEQUENTIAL);
      return new Registration(session.node(created.path(), codec), created);
    } catch (RuntimeException | InterruptedException failure) {
      if (session.state() == Session.State.SUSPENDED) {
        session.close();
      }

      throw failure;
    }
  }

  /// List handles in creation order. A member can leave before the caller reads its value.
  public List<Node<T>> list() throws InterruptedException {
    return directory.children().stream().map(path -> session.node(path, codec)).toList();
  }
}
