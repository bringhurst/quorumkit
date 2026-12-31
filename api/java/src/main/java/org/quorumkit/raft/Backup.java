package org.quorumkit.raft;

import java.nio.file.Path;
import org.jspecify.annotations.NullMarked;

/// Reserve room for one local copy of a published snapshot. Keep the enrollment of the source group
/// and the job names outside the voter. Never reuse a name after a lost reply.
///
/// @param spool existing private directory outside the voter store
/// @param instance one lifetime of the source group
/// @param job fresh name in this queue
/// @param minimumIndex last entry the image must include, or zero for any published cut
/// @param queueBytes maximum queue size in bytes
/// @param reserveBytes bytes to leave free on the volume
@NullMarked
public record Backup(
    Path spool,
    String instance,
    String job,
    long minimumIndex,
    long queueBytes,
    long reserveBytes) {
  /// Check names and limits before the worker touches the queue.
  public Backup {
    if (spool.toString().isEmpty() || !valid(instance) || !valid(job)) {
      throw new IllegalArgumentException("Check the backup queue, instance and job");
    }
    if (minimumIndex < 0
        || minimumIndex == Long.MAX_VALUE
        || queueBytes <= 0
        || reserveBytes <= 0) {
      throw new IllegalArgumentException("Check the backup index and space limits");
    }
  }

  private static boolean valid(String name) {
    return name.matches("[a-z0-9_-]{1,128}");
  }

  byte[] encode(String group, String format) {
    return new NativeDriver.Request()
        .text(spool.toString())
        .text(instance)
        .text(job)
        .text(group)
        .text(format)
        .number(minimumIndex)
        .number(queueBytes)
        .number(reserveBytes)
        .toByteArray();
  }
}
