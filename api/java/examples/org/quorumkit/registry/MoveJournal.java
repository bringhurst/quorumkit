package org.quorumkit.registry;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.EnumMap;
import java.util.HashMap;
import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.raft.CommitPosition;
import org.quorumkit.registry.ApprovedPlan.Operation;
import org.quorumkit.registry.VoterMove.Stage;

/// Did Alice hear back from the leader? Write each stage before making its call. The first record
/// after a voter change includes the receipt. A crash can leave ADD as the last record even after D
/// gets a vote. Read the group again before deciding what to do.
@NullMarked
public final class MoveJournal {
  /// A copy for the operator. Only Raft issues a [CommitPosition].
  public record Receipt(Operation operation, long term, long index) {}

  /// The last stage might never have started. RESERVE is present from the start of the window.
  public record Progress(
      Operation last, List<Stage> entered, Optional<Receipt> added, Optional<Receipt> removed) {
    @SuppressWarnings("Var") // Copy the stages before assigning the field.
    public Progress {
      entered = List.copyOf(entered);
    }
  }

  // Nine stages, each with a short name, two log coordinates and a SHA3-512 checksum.
  private static final int LIMIT = 1024;

  private final Path file;
  private final Approval approval;
  private final ApprovedPlan.Key key;
  private byte[] prefix;

  private MoveJournal(Path home, ApprovedPlan saved, int row) throws IOException {
    file = home.resolve(Integer.toString(row));
    approval = saved.approvals().get(row);
    key = saved.key();

    // The ticket digest covers the generation and the ordered list of approvals. Keep group
    // names out of file paths. Every checksum covers the entire prefix back to this header.
    var header = "Registry.Move1 " + key.digest() + " " + row + "\n";
    prefix = header.getBytes(StandardCharsets.US_ASCII);
    append(Stage.RESERVE, 0, 0);
  }

  /// Use one new directory per ticket under a trusted parent. Leave any failed installation for
  /// inspection. A single operator owns the directory until the run stops.
  public static FleetRun start(Path home, ApprovedPlan saved, SpareSlots slots) throws IOException {
    return new FleetRun(slots, saved.plan(), saved.approvals(), create(home, saved));
  }

  // Install every journal before starting the first group. A simulation can stop the controller
  // on either side of a write and leave all the replicas running.
  static VoterMove.Progress create(Path home, ApprovedPlan saved) throws IOException {
    Files.createDirectory(home);
    var journals = new HashMap<String, MoveJournal>();
    for (int row = 0; row < saved.approvals().size(); row++) {
      var journal = new MoveJournal(home, saved, row);
      Files.write(
          journal.file, journal.prefix, StandardOpenOption.CREATE_NEW, StandardOpenOption.SYNC);
      journals.put(journal.approval.group(), journal);
    }

    sync(home);
    sync(home.resolve(".."));

    return (group, stage, receipt) ->
        Optional.ofNullable(journals.get(group)).orElseThrow().enter(stage, receipt);
  }

  private static void sync(Path directory) throws IOException {
    try (var channel = FileChannel.open(directory, StandardOpenOption.READ)) {
      channel.force(true);
    }
  }

  private void enter(Stage stage, Optional<CommitPosition> receipt) throws IOException {
    if (receipt.isPresent() && !receipt.get().group().equals(approval.group())) {
      throw new IOException("Receipt belongs to another group");
    }

    if (!Arrays.equals(prefix, load())) {
      throw new IOException("Move journal changed during the run");
    }

    int start = prefix.length;
    append(
        stage,
        receipt.map(CommitPosition::term).orElse(0L),
        receipt.map(CommitPosition::index).orElse(0L));
    Files.write(
        file,
        Arrays.copyOfRange(prefix, start, prefix.length),
        StandardOpenOption.APPEND,
        StandardOpenOption.SYNC,
        LinkOption.NOFOLLOW_LINKS);
  }

  private void append(Stage stage, long term, long index) throws IOException {
    var bytes = new ByteArrayOutputStream();
    try (var out = new DataOutputStream(bytes)) {
      out.write(prefix);
      out.writeUTF(stage.name());
      out.writeLong(term);
      out.writeLong(index);
      out.write(ApprovedPlan.checksum(bytes.toByteArray()));
    }

    prefix = bytes.toByteArray();
  }

  /// Inspect one group after the writer stops. Reopen the approved plan with the operator's ticket
  /// first. A missing or damaged record needs review. This call never contacts a replica.
  public static Progress read(Path home, ApprovedPlan saved, String group) throws IOException {
    for (int row = 0; row < saved.approvals().size(); row++) {
      if (saved.approvals().get(row).group().equals(group)) {
        var journal = new MoveJournal(home, saved, row);
        return journal.decode(journal.load());
      }
    }

    throw new IOException("No approved move for " + group);
  }

  private byte[] load() throws IOException {
    var parent = file.getParent();
    if (parent == null
        || !Files.isDirectory(parent, LinkOption.NOFOLLOW_LINKS)
        || !Files.isRegularFile(file, LinkOption.NOFOLLOW_LINKS)) {
      throw new IOException("Expected a regular move journal");
    }

    try (var input = Files.newInputStream(file, LinkOption.NOFOLLOW_LINKS)) {
      var bytes = input.readNBytes(LIMIT + 1);
      if (bytes.length > LIMIT) {
        throw new IOException("Move journal exceeds 1 KiB");
      }

      return bytes;
    }
  }

  private Operation operation(Stage stage) {
    return new Operation(key, approval.group(), stage);
  }

  private Progress decode(byte[] bytes) throws IOException {
    var entered = new ArrayList<>(List.of(Stage.RESERVE));
    var receipts = new EnumMap<Stage, Receipt>(Stage.class);

    try (var in = new DataInputStream(new ByteArrayInputStream(bytes))) {
      in.skipNBytes(prefix.length);
      while (in.available() > 0) {
        var stage = Stage.valueOf(in.readUTF());
        long term = in.readLong();
        long index = in.readLong();
        in.skipNBytes(64);

        var previous = entered.getLast();
        if (!follows(previous, stage)) {
          throw new IOException("Unexpected stage in move journal");
        }

        if (previous == Stage.ADD) {
          if (term != approval.original().term()
              || index < 1
              || index - approval.original().appliedIndex() < 2) {
            throw new IOException("Check the addition receipt");
          }

          receipts.put(previous, new Receipt(operation(previous), term, index));
        } else if (previous == Stage.REMOVE) {
          var first = Optional.ofNullable(receipts.get(Stage.ADD)).orElseThrow();
          // A handoff adds a term-opening entry before the two entries that remove C.
          int handoff = entered.contains(Stage.TRANSFER) ? 1 : 0;
          if (term < 1
              || term != first.term() + handoff
              || index < 1
              || index - first.index() < 2 + handoff) {
            throw new IOException("Check the removal receipt");
          }

          receipts.put(previous, new Receipt(operation(previous), term, index));
        } else if (term != 0 || index != 0) {
          throw new IOException("Unexpected receipt in move journal");
        }

        append(stage, term, index);
        entered.add(stage);
      }
    } catch (IllegalArgumentException invalid) {
      throw new IOException("Unknown stage in move journal", invalid);
    }

    if (!Arrays.equals(bytes, prefix)) {
      throw new IOException("Check the move journal against the ticket");
    }

    return new Progress(
        operation(entered.getLast()),
        entered,
        Optional.ofNullable(receipts.get(Stage.ADD)),
        Optional.ofNullable(receipts.get(Stage.REMOVE)));
  }

  private static boolean follows(Stage previous, Stage next) {
    return switch (previous) {
      case RESERVE -> next == Stage.START;
      case START -> next == Stage.ADD;
      case ADD -> next == Stage.WAIT_FOR_LEARNER;
      case WAIT_FOR_LEARNER -> next == Stage.CHECK_FOUR;
      case CHECK_FOUR -> next == Stage.TRANSFER || next == Stage.REMOVE;
      case TRANSFER -> next == Stage.RECHECK_FOUR;
      case RECHECK_FOUR -> next == Stage.REMOVE;
      case REMOVE -> next == Stage.CHECK_THREE;
      case CHECK_THREE -> false;
    };
  }
}
