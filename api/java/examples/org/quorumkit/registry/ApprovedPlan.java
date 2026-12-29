package org.quorumkit.registry;

import java.io.IOException;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.HexFormat;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.registry.RaftFleet.Plan;
import org.quorumkit.registry.VoterMove.Stage;

/// Did Alice approve D or E? Save the plan before starting a learner. Keep the key with the
/// operator's ticket, separate from the file. The ticket identifies the work. Only the group's
/// leader can admit a change. Opening the ticket makes no call to a group.
@NullMarked
public final class ApprovedPlan {
  /// The operator assigns a fresh generation to each approval. The digest detects a damaged or
  /// misplaced file. Use a trusted directory and keep the ticket under the operator's control.
  public record Key(String id, long generation, String digest) {}

  /// Identify a step on the ticket. A later attempt needs a new ticket.
  public record Operation(Key key, String group, Stage stage) {}

  private final Key key;
  private final Plan plan;
  private final List<Approval> approvals;

  ApprovedPlan(Key key, Plan plan, List<Approval> approvals) {
    this.key = key;
    this.plan = plan;
    this.approvals = List.copyOf(approvals);
  }

  Key key() {
    return key;
  }

  public Plan plan() {
    return plan;
  }

  public List<Approval> approvals() {
    return approvals;
  }

  public Operation operation(String group, Stage stage) {
    if (approvals.stream().noneMatch(approval -> approval.group().equals(group))) {
      throw new IllegalArgumentException("No approval for " + group);
    }

    return new Operation(key, group, stage);
  }

  /// Create a new file. A failed save leaves any partial file for inspection. Start work only after
  /// recording the returned key on the operator's ticket.
  public static Key save(Path file, long generation, Plan plan, List<Approval> approvals)
      throws IOException {
    if (generation < 1) {
      throw new IllegalArgumentException("Choose a positive generation");
    }

    var bytes = PlanFile.encode(generation, plan, plan.selected(approvals));
    var key = new Key(plan.id(), generation, digest(bytes));

    var directory = file.toAbsolutePath().getParent();
    if (directory == null) {
      throw new IllegalArgumentException("Choose a file inside a directory");
    }

    Files.write(file, bytes, StandardOpenOption.CREATE_NEW, StandardOpenOption.SYNC);
    try (var parent = FileChannel.open(directory, StandardOpenOption.READ)) {
      parent.force(true);
    }

    return key;
  }

  /// Read the original approval, including groups that had to wait. Inspect current membership and
  /// the learner disk before deciding what to do after an interruption.
  public static ApprovedPlan open(Path file, Key expected) throws IOException {
    if (!Files.isRegularFile(file, LinkOption.NOFOLLOW_LINKS)) {
      throw new IOException("Expected a regular plan file");
    }

    try (var input = Files.newInputStream(file, LinkOption.NOFOLLOW_LINKS)) {
      var bytes = input.readNBytes(PlanFile.LIMIT + 1);
      if (bytes.length > PlanFile.LIMIT || !expected.digest().equals(digest(bytes))) {
        throw new IOException("Check the plan against the operator's ticket");
      }

      return PlanFile.decode(bytes, expected);
    }
  }

  private static String digest(byte[] bytes) throws IOException {
    return HexFormat.of().formatHex(checksum(bytes));
  }

  static byte[] checksum(byte[] bytes) throws IOException {
    try {
      return MessageDigest.getInstance("SHA3-512").digest(bytes);
    } catch (NoSuchAlgorithmException missing) {
      throw new IOException(missing);
    }
  }
}
