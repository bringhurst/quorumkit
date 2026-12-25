package org.quorumkit.bpcon;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.nio.ByteBuffer;
import java.util.HashSet;
import java.util.List;
import org.jspecify.annotations.NullMarked;

/// The drawing the customer entered. Each group, configuration and slot names one independent
/// decision. Look up these fields in the shop's trusted records before checking a receipt.
///
/// @param group shop name in 1 to 255 UTF-8 bytes
/// @param configuration nonzero unsigned configuration number
/// @param voters keys in voter order, starting with voter zero
/// @param slot nonzero unsigned drawing number in this configuration
@NullMarked
public record Drawing(String group, long configuration, List<VoterKey> voters, long slot) {
  /// Copy the fixed roster. Each voter gets one seat.
  ///
  /// @param group shop name
  /// @param configuration configuration number
  /// @param voters 3f + 1 key pairs, up to 64 voters. Give each key one seat.
  /// @param slot drawing number
  /// @throws IllegalArgumentException for an invalid name, number or roster
  public Drawing(String group, long configuration, List<VoterKey> voters, long slot) {
    if (group.isEmpty()
        || group.length() > 255
        || group.getBytes(UTF_8).length > 255
        || !UTF_8.newEncoder().canEncode(group)
        || configuration == 0
        || slot == 0) {
      throw new IllegalArgumentException("Invalid BPCon drawing");
    }
    if (voters.size() > 64 || voters.size() % 3 != 1) {
      throw new IllegalArgumentException("Choose 3f + 1 voters, up to 64");
    }

    this.group = group;
    this.configuration = configuration;
    this.voters = List.copyOf(voters);
    this.slot = slot;

    var ed = new HashSet<String>();
    var ml = new HashSet<String>();
    for (var voter : this.voters) {
      if (!ed.add(voter.ed25519()) || !ml.add(voter.mlDsa65())) {
        throw new IllegalArgumentException("Repeated BPCon voter key");
      }
    }
  }

  // The native verifier and voter read the same trusted fields before any evidence.
  byte[] header() {
    var name = group.getBytes(UTF_8);
    var header =
        ByteBuffer.allocate(
            Integer.BYTES + name.length + 2 * Long.BYTES + 1 + voters.size() * VoterKey.BYTES);
    header
        .putInt(name.length)
        .put(name)
        .putLong(configuration)
        .putLong(slot)
        .put((byte) voters.size());

    for (var voter : voters) {
      header.put(voter.bytes());
    }
    return header.array();
  }
}
