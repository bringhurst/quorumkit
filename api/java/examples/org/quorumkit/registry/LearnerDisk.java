package org.quorumkit.registry;

import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.util.Arrays;
import java.util.TreeMap;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Raft;
import org.quorumkit.raft.Replica;
import org.quorumkit.raft.Transport;
import org.quorumkit.registry.SpareSlots.Held;
import org.quorumkit.registry.SpareSlots.Spare;

/// D lost power during a move. Which log should it open? Give each spare one directory under a
/// trusted parent on the host. Record the move beside the log before starting the learner. On every
/// restart check the same move and let Raft recover the votes. See Ongaro's dissertation, §4.2.1.
@NullMarked
public final class LearnerDisk<S, C, R> {
  private final Spare spare;
  private final Path slot;
  private final Path owner;
  private final Raft peer;
  private final StateMachine<S, C, R> machine;

  public LearnerDisk(Spare spare, Path slot, Transport link, StateMachine<S, C, R> machine) {
    this.spare = spare;
    this.slot = slot.toAbsolutePath();
    owner = this.slot.resolve("owner");
    peer = Raft.group(spare.group()).localPeer(spare.peer()).directory(this.slot).transport(link);
    this.machine = machine;
  }

  /// First start only. Leave a failed installation for the operator to inspect. The host owns the
  /// returned replica and keeps it running after the move.
  public Replica<S, C, R> create(Held reservation) throws IOException, InterruptedException {
    var bytes = label(reservation.approval());
    Files.createDirectory(slot);
    Files.write(owner, bytes, StandardOpenOption.CREATE_NEW, StandardOpenOption.SYNC);
    sync(slot);
    sync(slot.resolve(".."));

    return peer.joinAsLearner().open(machine);
  }

  /// Reopen the same store before or after promotion. A missing file stops recovery.
  public Replica<S, C, R> reopen(Approval approved) throws IOException, InterruptedException {
    var expected = label(approved);
    if (!Files.isDirectory(slot, LinkOption.NOFOLLOW_LINKS)) {
      throw new IOException("Missing learner directory");
    }

    try (var input = Files.newInputStream(owner, LinkOption.NOFOLLOW_LINKS)) {
      if (!Arrays.equals(expected, input.readNBytes(expected.length + 1))) {
        throw new IOException("Check the owner of the learner disk");
      }
    }

    return peer.open(machine);
  }

  private static void sync(Path directory) throws IOException {
    try (var channel = FileChannel.open(directory, StandardOpenOption.READ)) {
      channel.force(true);
    }
  }

  // Compare the whole assignment on restart. Sort the host names so the map's iteration order
  // cannot change the label. Other corrections can advance the applied index during a move.
  private byte[] label(Approval approval) throws IOException {
    var move = approval.move();
    if (!spare.equals(new Spare(approval.group(), move.add().name(), approval.learner()))) {
      throw new IllegalArgumentException("Move belongs to a different spare");
    }

    var bytes = new ByteArrayOutputStream();
    try (var out = new DataOutputStream(bytes)) {
      out.writeUTF("Registry.Learner1");
      out.writeUTF(approval.plan().id());
      out.writeUTF(approval.plan().purpose().name());
      out.writeUTF(spare.group());
      out.writeUTF(spare.host());
      out.writeUTF(spare.peer());
      out.writeUTF(move.add().zone());
      out.writeUTF(move.remove());
      out.writeInt(approval.losses());

      out.writeLong(approval.original().term());
      out.writeLong(approval.original().configurationIndex());
      var voters = new TreeMap<>(move.group().voters());
      out.writeInt(voters.size());
      for (var entry : voters.entrySet()) {
        out.writeUTF(entry.getKey());
        out.writeUTF(entry.getValue());
      }
    }

    return bytes.toByteArray();
  }
}
