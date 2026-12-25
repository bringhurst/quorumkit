package org.quorumkit.paxos;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.nio.ByteBuffer;
import java.util.List;
import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// Which shop sent the vote? Pass the whole policy to the driver at open. The driver puts it on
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

  static byte[] open(PaxosGroup group, Optional<byte[]> image) {
    var name = group.group().getBytes(UTF_8);
    var format = group.checkpointFormat().orElse("").getBytes(UTF_8);
    var bytes = image.orElseGet(() -> new byte[0]);
    int limit = format.length == 0 ? Paxos.MAX_IMAGE_BYTES : Paxos.MAX_GENERATION_BYTES;
    if (bytes.length > limit + overhead(group)) {
      throw new IllegalStateException("Paxos image exceeds the log limit");
    }

    // For named sets the open call always includes a format length. Zero means a full log.
    boolean includeFormat = group instanceof VotingSets || format.length != 0;
    int header = Integer.BYTES + name.length + Long.BYTES + policyBytes(group);
    int encoding = includeFormat ? Integer.BYTES + format.length : 0;
    var out = ByteBuffer.allocate(header + encoding + 1 + bytes.length);

    out.putInt(name.length).put(name).putLong(group.size());
    switch (group) {
      case Paxos counts -> out.putLong(counts.prepareCount()).putLong(counts.acceptCount());
      case VotingSets sets -> {
        put(out, sets.prepares());
        put(out, sets.accepts());
      }
    }

    if (includeFormat) {
      out.putInt(format.length).put(format);
    }

    out.put((byte) (image.isPresent() ? 1 : 0)).put(bytes);
    return out.array();
  }
}
