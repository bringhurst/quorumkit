package org.quorumkit.coordination;

import com.fasterxml.jackson.annotation.JsonProperty;
import com.fasterxml.jackson.annotation.JsonPropertyOrder;
import com.google.errorprone.annotations.Var;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.machine.Transition;
import tools.jackson.databind.json.JsonMapper;

/// The coordination service is an ordinary replicated state machine. A transaction edits a private
/// copy of the tree. A failed comparison discards that copy. The same transition saves the
/// session's last reply. A new leader can recover a lost reply.
///
/// Keep values and trees small. Each snapshot includes the nodes, their versions, the revision
/// counter and every live session's last receipt.
@NullMarked
public final class Tree {
  static final JsonMapper JSON = JsonMapper.shared();
  static final Value ROOT = new Value("", new Version("/", 0, 0), 0);

  enum Action {
    OPEN,
    READ,
    MUTATE,
    CLOSE,
    EXPIRE
  }

  enum Kind {
    CREATE,
    SET,
    CHECK,
    DELETE
  }

  enum Result {
    OK,
    CONFLICT,
    EXPIRED,
    STALE
  }

  record Edit(
      Kind kind,
      String path,
      String data,
      Optional<Version> expected,
      boolean ephemeral,
      boolean sequential) {
    Edit {
      validate(path);
      if (path.equals("/") || (kind == Kind.CREATE) == expected.isPresent()) {
        throw new IllegalArgumentException("Invalid edit");
      }
    }
  }

  /// A service request. Clients build requests through [Session] and [Node].
  ///
  /// @param action operation to perform
  /// @param session session ID, or zero when opening a session
  /// @param sequence mutation number used to recognize a retry or a renewal
  /// @param edits checks and changes to apply together
  /// @param path absolute path to read
  /// @param after last tree revision seen by a watch, or -1 for an immediate read
  public record Command(
      Action action, long session, long sequence, List<Edit> edits, String path, long after) {
    /// Capture the request and take a copy of its edits.
    ///
    /// @param action tree operation to perform
    /// @param session ID of the calling session, or zero to open one
    /// @param sequence mutation number for replay and expiry checks
    /// @param edits ordered checks and updates
    /// @param path absolute path of the read, or `/` for other operations
    /// @param after last revision observed by a watch, or -1 for an immediate read
    /// @throws IllegalArgumentException if the path is invalid
    public Command(
        Action action, long session, long sequence, List<Edit> edits, String path, long after) {
      validate(path);
      this.action = action;
      this.session = session;
      this.sequence = sequence;
      this.edits = List.copyOf(edits);
      this.path = path;
      this.after = after;
    }
  }

  @JsonPropertyOrder({"data", "version", "owner"})
  record Value(String data, Version version, long owner) {}

  @JsonPropertyOrder({"sequence", "reply"})
  record Lease(long sequence, Reply reply) {}

  @JsonPropertyOrder({"revision", "nodes", "sessions"})
  record Image(long revision, Map<String, Value> nodes, Map<Long, Lease> sessions) {
    Image(long revision, Map<String, Value> nodes, Map<Long, Lease> sessions) {
      this.revision = revision;
      this.nodes = Map.copyOf(nodes);
      this.sessions = Map.copyOf(sessions);
    }
  }

  /// A receipt or an observation at a single tree revision.
  ///
  /// @param result outcome of the request
  /// @param revision tree revision at which the service answered the request
  /// @param path path read, last path edited or path that failed a check
  /// @param value stored value and version for a read of an existing node
  /// @param childPaths absolute paths of the node's immediate children, in lexical order
  @JsonPropertyOrder({"result", "revision", "path", "value", "children"})
  public record Reply(
      Result result,
      long revision,
      String path,
      Optional<Value> value,
      @JsonProperty("children") List<String> childPaths) {
    /// Capture the reply and take a copy of the child paths.
    ///
    /// @param result outcome of the request
    /// @param revision tree revision at the time of the reply
    /// @param path observed path or the path of the last attempted edit
    /// @param value node contents and version for a successful lookup
    /// @param childPaths full paths of immediate children in lexical order
    public Reply(
        Result result, long revision, String path, Optional<Value> value, List<String> childPaths) {
      this.result = result;
      this.revision = revision;
      this.path = path;
      this.value = value;
      this.childPaths = List.copyOf(childPaths);
    }
  }

  final Image image;

  private Tree(Image image) {
    this.image = image;
  }

  /// Open the same machine on every peer. Only the commands and snapshots cross the wire.
  ///
  /// @return a tree with an empty root and codecs for commands and snapshots
  public static StateMachine<Tree, Command, Reply> stateMachine() {
    var initial = new Tree(new Image(0, Map.of("/", ROOT), Map.of()));
    return StateMachine.returningCustomResult(initial, codec(Command.class), Tree::apply)
        .snapshotsWith("tree/2", TreeImage.CODEC.map(Tree::new, tree -> tree.image));
  }

  private static <T> Codec<T> codec(Class<T> type) {
    return Codec.of(JSON::writeValueAsBytes, bytes -> JSON.readValue(bytes, type));
  }

  static void validate(String path) {
    if (!path.startsWith("/")
        || path.contains("//")
        || path.indexOf('\0') >= 0
        || (path.length() > 1 && path.endsWith("/"))) {
      throw new IllegalArgumentException("Use an absolute path");
    }
  }

  static String child(String parent, String name) {
    return (parent.equals("/") ? "" : parent) + "/" + name;
  }

  static String parent(String path) {
    int slash = path.lastIndexOf('/');
    return slash == 0 ? "/" : path.substring(0, slash);
  }

  Reply observe(Command command) {
    if (!image.sessions.containsKey(command.session)) {
      return receipt(Result.EXPIRED, image.revision, command.path);
    }

    var path = command.path;
    var children =
        image.nodes.keySet().stream()
            .filter(key -> !key.equals("/") && parent(key).equals(path))
            .sorted()
            .toList();
    return new Reply(
        Result.OK,
        image.revision,
        path,
        Optional.ofNullable(image.nodes.get(path)),
        List.copyOf(children));
  }

  private static Reply receipt(Result result, long revision, String path) {
    return new Reply(result, revision, path, Optional.empty(), List.of());
  }

  /// Did Alice's correction commit before the reply went missing? A repeated sequence number gets
  /// the saved reply. Each new request works on a private copy. Save a failed comparison too, so a
  /// retry still gets the original refusal if the name changes again.
  private Transition<Tree, Reply> apply(Command command) {
    long revision = Math.incrementExact(image.revision);
    long id = command.session;
    var sessions = new HashMap<>(image.sessions);
    var lease = sessions.get(id);
    @Var var reply = receipt(Result.OK, revision, "/");

    if (command.action == Action.OPEN) {
      sessions.put(revision, new Lease(0, reply));
      return new Transition<>(new Tree(new Image(revision, image.nodes, sessions)), reply);
    }

    if (lease == null) {
      return new Transition<>(this, receipt(Result.EXPIRED, image.revision, "/"));
    }

    if (command.action == Action.CLOSE || command.action == Action.EXPIRE) {
      if (command.action == Action.EXPIRE && lease.sequence != command.sequence) {
        return new Transition<>(this, receipt(Result.STALE, image.revision, "/"));
      }

      sessions.remove(id);
      var nodes = new HashMap<>(image.nodes);
      nodes.values().removeIf(value -> value.owner == id);
      return new Transition<>(new Tree(new Image(revision, nodes, sessions)), reply);
    }

    if (command.sequence == lease.sequence) {
      return new Transition<>(this, lease.reply);
    }

    if (command.action != Action.MUTATE || command.sequence != lease.sequence + 1) {
      return new Transition<>(this, receipt(Result.STALE, image.revision, "/"));
    }

    var nodes = new HashMap<>(image.nodes);
    for (var edit : command.edits) {
      var path =
          edit.sequential ? edit.path + String.format(Locale.ROOT, "%020d", revision) : edit.path;
      if (!edit(nodes, edit, path, id, revision)) {
        reply = receipt(Result.CONFLICT, revision, path);
        break;
      }

      reply = receipt(Result.OK, revision, path);
    }

    sessions.put(id, new Lease(command.sequence, reply));
    var next = new Image(revision, reply.result == Result.OK ? nodes : image.nodes, sessions);
    return new Transition<>(new Tree(next), reply);
  }

  private static boolean edit(
      Map<String, Value> nodes, Edit edit, String path, long id, long revision) {
    var current = nodes.get(path);
    if (edit.kind == Kind.CREATE) {
      var parent = nodes.get(parent(path));
      if (parent == null || parent.owner != 0 || current != null) {
        return false;
      }

      nodes.put(
          path,
          new Value(edit.data, new Version(path, revision, revision), edit.ephemeral ? id : 0));
      return true;
    }

    if (current == null || !current.version.equals(edit.expected.orElseThrow())) {
      return false;
    }
    if (edit.kind == Kind.SET) {
      var version = new Version(path, current.version.creationRevision(), revision);
      nodes.put(path, new Value(edit.data, version, current.owner));
    } else if (edit.kind == Kind.DELETE) {
      if (nodes.keySet().stream().anyMatch(key -> parent(key).equals(path))) {
        return false;
      }
      nodes.remove(path);
    }

    return true;
  }
}
