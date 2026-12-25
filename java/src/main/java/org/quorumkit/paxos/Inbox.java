package org.quorumkit.paxos;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.time.Duration;
import java.util.ArrayDeque;
import java.util.Arrays;
import java.util.Optional;
import java.util.function.LongSupplier;
import org.checkerframework.checker.nullness.qual.Nullable;
import org.jspecify.annotations.NullMarked;

/// B stops in a disk write. A sends a whole window of accepts and decisions. Will C's prepare still
/// get through? Leave a separate queue for recovery. Alternate between the two queues when both
/// have work. The service holds its lock for every call here.
@NullMarked
final class Inbox {
  private static final int WINDOW = 256;
  private static final int SLOT_BYTES = 16 * 1024 * 1024;
  private static final int RECOVERY_BYTES = Paxos.MAX_IMAGE_BYTES - 3;

  static final class Packet {
    final int sender;
    final byte[] bytes;

    Packet(int sender, byte[] bytes) {
      this.sender = sender;
      this.bytes = bytes.clone();
    }
  }

  private static final class Queue {
    private final ArrayDeque<Packet> packets = new ArrayDeque<>();
    private final int[] counts = new int[64];
    private final int perSender;
    private final int byteLimit;
    private final LongSupplier clock;
    private int bytes;
    private int peakPackets;
    private int peakBytes;
    private long refused;
    private boolean stalled;
    private long since;
    private Optional<Duration> lastResume = Optional.empty();

    Queue(int perSender, int byteLimit, LongSupplier clock) {
      this.perSender = perSender;
      this.byteLimit = byteLimit;
      this.clock = clock;
    }

    boolean offer(int sender, byte[] body) {
      if (counts[sender] == perSender
          || packets.size() == 63 * WINDOW
          || body.length > byteLimit - bytes) {
        refused++;
        if (!stalled) {
          stalled = true;
          since = clock.getAsLong();
        }
        return false;
      }

      packets.addLast(new Packet(sender, body));
      counts[sender]++;
      bytes += body.length;
      peakPackets = Math.max(peakPackets, packets.size());
      peakBytes = Math.max(peakBytes, bytes);
      return true;
    }

    Packet remove() {
      var packet = packets.removeFirst();
      counts[packet.sender]--;
      bytes -= packet.bytes.length;
      if (stalled) {
        lastResume = Optional.of(Duration.ofNanos(clock.getAsLong() - since));
        stalled = false;
      }
      return packet;
    }

    InboxStatus.Queue status() {
      return new InboxStatus.Queue(
          packets.size(), bytes, peakPackets, peakBytes, refused, lastResume);
    }

    void clear() {
      packets.clear();
      Arrays.fill(counts, 0);
      bytes = 0;
      stalled = false;
    }
  }

  private final Queue slots;
  private final Queue recovery;
  private final int kindOffset;
  private final byte[] copyVersion;
  private boolean slotsNext;

  Inbox(PaxosGroup group, LongSupplier clock) {
    // Leave room per sender for one window of accepts and decisions, and two recovery packets.
    slots = new Queue(2 * WINDOW, SLOT_BYTES, clock);
    int extra = Header.overhead(group);
    recovery = new Queue(2, RECOVERY_BYTES + extra, clock);

    // Paxos1 and Paxos2 start with two strings and four 64-bit fields. Named groups replace
    // two counts with their masks. Checkpoint groups also name the application format.
    copyVersion = (group instanceof VotingSets ? "SetPaxosCopy1" : "PaxosCopy1").getBytes(UTF_8);
    int header =
        2 * Integer.BYTES + 6 + group.group().getBytes(UTF_8).length + 4 * Long.BYTES + extra;
    kindOffset =
        header
            + group
                .checkpointFormat()
                .map(name -> Integer.BYTES + name.getBytes(UTF_8).length)
                .orElse(0);
  }

  // This byte only sets the queue order. The native decoder still checks the whole packet.
  private boolean recovery(byte[] packet) {
    if (packet.length <= kindOffset) {
      return false;
    }
    if (Arrays.equals(packet, 4, 4 + copyVersion.length, copyVersion, 0, copyVersion.length)) {
      return true; // PaxosCopy1 carries checkpoint requests and pages.
    }
    return switch (packet[kindOffset]) {
      case 0, 1, 5 -> true; // Prepare, promise, preempted.
      case 6, 7, 8, 9 -> true; // Vote page, page request, missing range, checkpoint offer.
      default -> false;
    };
  }

  boolean offer(int sender, byte[] packet) {
    return (recovery(packet) ? recovery : slots).offer(sender, packet);
  }

  @Nullable Packet poll() {
    if (!recovery.packets.isEmpty() && (!slotsNext || slots.packets.isEmpty())) {
      slotsNext = true;
      return recovery.remove();
    }
    if (!slots.packets.isEmpty()) {
      slotsNext = false;
      return slots.remove();
    }
    return null;
  }

  InboxStatus status() {
    return new InboxStatus(slots.status(), recovery.status());
  }

  void clear() {
    slots.clear();
    recovery.clear();
  }
}
