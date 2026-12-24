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

  public Registration register(T value) throws InterruptedException {
    if (directory.find().isEmpty()) {
      directory.create("");
    }

    var parent = session.node(directory.path(), codec);
    try {
      var child = parent.createChild("member-", value, Mode.EPHEMERAL_SEQUENTIAL);
      return new Registration(child, child.read().version());
    } catch (RuntimeException | InterruptedException failure) {
      // A lost sequential create can leave an invisible contender in the queue.
      session.close();
      throw failure;
    }
  }

  /// List handles in creation order. A member can leave before the caller reads its value.
  public List<Node<T>> list() throws InterruptedException {
    return directory.children().stream().map(path -> session.node(path, codec)).toList();
  }
}
