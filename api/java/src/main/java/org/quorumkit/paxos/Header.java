package org.quorumkit.paxos;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.List;
import java.util.Optional;
import java.util.function.Consumer;
import org.jspecify.annotations.NullMarked;

/// Which group sent the vote? Pass the whole policy to the driver at open. The driver puts it on
/// disk and in every packet. See api/cpp/src/paxos/group.cpp and api/java/native/paxos/bridge.cpp.
@NullMarked
final class Header {
  // The "Set" prefix adds three bytes. Two tables replace two counts.
  private static final int COUNTS = 2 * Long.BYTES;
  static final int MAX_OVERHEAD = 3 + tables(2 * 64) - COUNTS;

  private Header() {}

  static void check(String group, int size, Optional<String> format) {
    checkName(group);
    format.ifPresent(Header::checkName);
    if (size < 1 || size > 64) {
      throw new IllegalArgumentException("Choose 1 to 64 peers");
    }
  }

  private static void checkName(String name) {
    if (name.isBlank()
        || name.length() > 255
        || !UTF_8.newEncoder().canEncode(name)
        || name.getBytes(UTF_8).length > 255) {
      throw new IllegalArgumentException("Choose a UTF-8 name of up to 255 bytes");
    }
  }

  private static int tables(int masks) {
    return 2 * Integer.BYTES + masks * Long.BYTES;
  }

  private static int policyBytes(PaxosGroup group) {
    return switch (group) {
      case Paxos counts -> COUNTS;
      case VotingSets sets -> tables(sets.prepares().size() + sets.accepts().size());
    };
  }

  static int overhead(PaxosGroup group) {
    return group instanceof VotingSets ? 3 + policyBytes(group) - COUNTS : 0;
  }

  private static void put(ByteBuffer out, List<Long> masks) {
    out.putInt(masks.size());
    for (long mask : masks) {
      out.putLong(mask);
    }
  }

  static byte[] open(PaxosGroup group, Journal journal) throws IOException {
    if (journal instanceof DirectoryJournal directory) {
      var path = directory.path().toString().getBytes(UTF_8);
      return header(
          group,
          1 + Integer.BYTES + path.length,
          out -> out.put((byte) 2).putInt(path.length).put(path));
    }

    var loaded = ((Journal.Storage) journal).load();
    if (loaded.isEmpty()) {
      return header(group, 1, out -> out.put((byte) 0));
    }

    var saved = loaded.orElseThrow();
    var cursor = saved.cursor();
    var base = saved.base();
    var segment = saved.segment();
    if (base.remaining() > Paxos.MAX_GENERATION_BYTES + overhead(group)
        || segment.remaining() != cursor.bytes()
        || cursor.bytes() > 128 * 1024 * 1024) {
      throw new IllegalStateException("Wrong Paxos journal length");
    }

    int bytes = 1 + 2 * Long.BYTES + 3 * Integer.BYTES + base.remaining() + segment.remaining();
    return header(
        group,
        bytes,
        out -> {
          out.put((byte) 1)
              .putLong(cursor.base())
              .putLong(cursor.sequence())
              .putInt(cursor.bytes());
          out.putInt(base.remaining()).put(base);
          out.putInt(segment.remaining()).put(segment);
        });
  }

  static byte[] book(PaxosGroup group, byte[] instance, byte[] record) {
    return header(
        group,
        Integer.BYTES + instance.length + record.length,
        out -> out.putInt(instance.length).put(instance).put(record));
  }

  private static byte[] header(PaxosGroup group, int suffixBytes, Consumer<ByteBuffer> suffix) {
    var name = group.group().getBytes(UTF_8);
    var format = group.checkpointFormat().orElse("").getBytes(UTF_8);
    int header = 2 * Integer.BYTES + name.length + Long.BYTES + policyBytes(group) + format.length;
    var out = ByteBuffer.allocate(header + suffixBytes);

    out.putInt(name.length).put(name).putLong(group.size());
    switch (group) {
      case Paxos counts -> out.putLong(counts.prepareCount()).putLong(counts.acceptCount());
      case VotingSets sets -> {
        put(out, sets.prepares());
        put(out, sets.accepts());
      }
    }

    out.putInt(format.length).put(format);
    suffix.accept(out);
    return out.array();
  }
}
