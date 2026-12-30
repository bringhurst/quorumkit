package org.quorumkit.paxos;

import java.util.Optional;
import org.jspecify.annotations.NullMarked;

/// How many replies does the leader need? With five peers, four promises let a leader choose each
/// command with two votes. Every set of four includes someone from any pair of voters. See
/// [VotingSets] for groups that need particular voters to answer.
///
/// @param group unique name for this fixed group and log
/// @param size number of peers, from 1 through 64
/// @param prepareCount promises needed to take over the log
/// @param acceptCount votes needed to choose a command in one slot
/// @param checkpointFormat name of the saved state format, empty for a full log
@NullMarked
public record Paxos(
    String group, int size, int prepareCount, int acceptCount, Optional<String> checkpointFormat)
    implements PaxosGroup {
  /// Maximum encoded size of one command in bytes.
  public static final int MAX_COMMAND_BYTES = 1024;

  /// Maximum encoded size of the application state and all its receipts in bytes.
  public static final int MAX_STATE_BYTES = 8 * 1024 * 1024;

  /// Maximum number of open slots above a checkpoint, including read markers.
  public static final int MAX_SLOTS = 65536;

  // See the disk and packet sizes in quorumkit/paxos/driver.hpp.
  static final int MAX_PACKET_BYTES = 59 + 255 + MAX_SLOTS * (21 + MAX_COMMAND_BYTES);
  static final int MAX_GENERATION_BYTES =
      MAX_PACKET_BYTES + 3 + 4 + 255 + 8 + 8 + 4 + MAX_STATE_BYTES + 4 + 8;

  /// Start with a full log.
  ///
  /// @param group unique name for this fixed group and log
  /// @param size number of acceptors
  /// @param prepareCount promises needed to lead
  /// @param acceptCount votes needed to choose a command
  public Paxos(String group, int size, int prepareCount, int acceptCount) {
    this(group, size, prepareCount, acceptCount, Optional.empty());
  }

  /// Check the group name and cross-phase intersection rule from Flexible Paxos, section 3.
  ///
  /// @param group nonblank UTF-8 name for the group
  /// @param size number of acceptors
  /// @param prepareCount prepare quorum size
  /// @param acceptCount accept quorum size
  /// @param checkpointFormat name of the application state format, empty for a full log
  /// @throws IllegalArgumentException for an invalid name, size or quorum pair
  public Paxos {
    Header.check(group, size, checkpointFormat);
    if (prepareCount < 1
        || prepareCount > size
        || acceptCount < 1
        || acceptCount > size
        || prepareCount + acceptCount <= size) {
      throw new IllegalArgumentException("Choose intersecting quorums within 1 to 64 peers");
    }
  }

  /// Use a majority in both phases.
  ///
  /// @param group unique name for this group and log
  /// @param size number of peers
  /// @return a fixed group with matching quorum sizes
  public static Paxos majority(String group, int size) {
    int count = size / 2 + 1;
    return new Paxos(group, size, count, count);
  }

  @Override
  public Paxos withCheckpoints(String format) {
    return new Paxos(group, size, prepareCount, acceptCount, Optional.of(format));
  }
}
