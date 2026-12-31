// Does an offline reader return the original result when Alice retries payment 41?
import java.nio.ByteBuffer;
import java.nio.file.Path;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.machine.Transition;
import org.quorumkit.raft.Backup;
import org.quorumkit.raft.Raft;

final class BackupBook {
  private record Fee(int request, int amount) {}

  private record Receipt(Fee fee, int total) {}

  private static Transition<List<Receipt>, Integer> charge(List<Receipt> book, Fee fee) {
    for (var row : book) {
      if (row.fee.request == fee.request) {
        return new Transition<>(book, row.fee.equals(fee) ? row.total : -1);
      }
    }
    int total = (book.isEmpty() ? 0 : book.getLast().total) + fee.amount;
    var next = new ArrayList<>(book);
    next.add(new Receipt(fee, total));
    return new Transition<>(List.copyOf(next), total);
  }

  private static byte[] encode(List<Receipt> book) {
    var out = ByteBuffer.allocate(1 + 3 * book.size());
    out.put((byte) book.size());
    for (var row : book) {
      out.put((byte) row.fee.request).put((byte) row.fee.amount).put((byte) row.total);
    }
    return out.array();
  }

  private static List<Receipt> decode(byte[] bytes) {
    var input = ByteBuffer.wrap(bytes);
    int count = Byte.toUnsignedInt(input.get());
    var state = List.<Receipt>of();
    for (int i = 0; i < count; i++) {
      var next = charge(state, new Fee(input.get(), input.get()));
      if (next.result() != input.get() || next.state().size() != i + 1) {
        throw new IllegalArgumentException("Invalid saved result");
      }
      state = next.state();
    }
    if (input.hasRemaining()) {
      throw new IllegalArgumentException("Unexpected trailing data");
    }
    return state;
  }

  public static void main(String[] args) throws Exception {
    if (args[0].equals("read")) {
      var state = decode(System.in.readNBytes(8));
      var retry = charge(state, new Fee(41, 7));
      var conflict = charge(retry.state(), new Fee(41, 1));
      var next = charge(conflict.state(), new Fee(43, 1));
      IO.println(retry.result() + " " + conflict.result() + " " + next.result());
      return;
    }
    if (!args[0].equals("write")) {
      throw new IllegalArgumentException("Expected read or write");
    }

    var root = Path.of(args[1]);
    var fees =
        Codec.<Fee>of(
            fee -> new byte[] {(byte) fee.request, (byte) fee.amount},
            bytes -> new Fee(bytes[0], bytes[1]));
    var machine =
        StateMachine.returningCustomResult(List.<Receipt>of(), fees, BackupBook::charge)
            .snapshotsWith("receipts/1", Codec.of(BackupBook::encode, BackupBook::decode));
    var group = Raft.group("fees").localPeer("a").directory(root.resolve("voter"));
    try (var worker = Executors.newSingleThreadExecutor();
        var voter = group.bootstrap("a").open(machine)) {
      var leader = voter.awaitLeadership(Duration.ofSeconds(5));
      leader.submit(new Fee(41, 7));
      var last = leader.submitWithPosition(new Fee(42, 2)).position();
      voter.saveSnapshot();
      var request =
          new Backup(root.resolve("queue"), "registry-2026", "morning", 3, 256L << 20, 64L << 20);
      var cut =
          voter.exportSnapshot(request, worker).toCompletableFuture().get(5, TimeUnit.SECONDS);
      if (!cut.orElseThrow().equals(last)) {
        throw new AssertionError("Wrong backup cut");
      }
    }
  }
}
