package org.quorumkit.swim;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import java.util.OptionalLong;
import java.util.function.Function;
import org.jspecify.annotations.NullMarked;

/// Which node relayed the reply? Node zero can help too. Read the outcome before choosing whether
/// to include the helper. These layouts follow `quorumkit/swim.h` on the 64-bit SDK.
@NullMarked
final class NativeStep {
  // C leaves four bytes after each enum to align the next field or array element.
  private static final MemoryLayout TAG =
      MemoryLayout.structLayout(JAVA_INT, MemoryLayout.paddingLayout(4));
  static final MemoryLayout REPORT = MemoryLayout.structLayout(JAVA_LONG, JAVA_LONG, TAG);
  private static final MemoryLayout VIEW = MemoryLayout.structLayout(JAVA_LONG, REPORT, JAVA_LONG);
  private static final MemoryLayout PACKET =
      MemoryLayout.structLayout(JAVA_LONG, ADDRESS, JAVA_LONG);
  private static final MemoryLayout TIMER =
      MemoryLayout.structLayout(TAG, MemoryLayout.sequenceLayout(6, JAVA_LONG));
  private static final MemoryLayout RESULT =
      MemoryLayout.structLayout(TAG, MemoryLayout.sequenceLayout(9, JAVA_LONG));
  static final MemoryLayout LAYOUT =
      MemoryLayout.structLayout(
          JAVA_LONG, ADDRESS, JAVA_LONG, ADDRESS, JAVA_LONG, ADDRESS, JAVA_LONG, ADDRESS);

  private NativeStep() {}

  static void putReport(MemorySegment row, Report report) {
    row.set(JAVA_LONG, 0, report.subject());
    row.set(JAVA_LONG, 8, report.incarnation());
    row.set(
        JAVA_INT,
        16,
        switch (report.state()) {
          case ALIVE -> 0;
          case SUSPECT -> 1;
          case DEAD -> 2;
          case LEFT -> 3;
        });
  }

  static void putTimer(MemorySegment row, Step.Timer timer) {
    row.set(
        JAVA_INT,
        0,
        switch (timer.kind()) {
          case ASK -> 0;
          case DEADLINE -> 1;
          case EXPIRE -> 2;
        });

    row.set(JAVA_LONG, 8, timer.observer());
    row.set(JAVA_LONG, 16, timer.subject());
    row.set(JAVA_LONG, 24, timer.boot());
    row.set(JAVA_LONG, 32, timer.sequence());
    row.set(JAVA_LONG, 40, timer.incarnation());
    row.set(JAVA_LONG, 48, timer.due());
  }

  static Step copy(MemorySegment step) {
    var packets = rows(step, 8, PACKET, NativeSwim.MAX_HELPERS, NativeStep::packet);
    var timers = rows(step, 24, TIMER, NativeSwim.MAX_PEERS + 1, NativeStep::timer);
    var changes = rows(step, 40, VIEW, NativeSwim.MAX_PEERS, NativeStep::view);

    return new Step(
        step.get(JAVA_LONG, 0), packets, timers, changes, result(step.get(ADDRESS, 56)));
  }

  private static <T> List<T> rows(
      MemorySegment step,
      long offset,
      MemoryLayout layout,
      int limit,
      Function<MemorySegment, T> read) {
    long count = step.get(JAVA_LONG, offset + 8);
    if (count < 0 || count > limit) {
      throw new IllegalStateException("Invalid SWIM row count");
    }

    long size = layout.byteSize();
    var data = step.get(ADDRESS, offset).reinterpret(count * size);
    var rows = new ArrayList<T>();
    for (int i = 0; i < count; i++) {
      rows.add(read.apply(data.asSlice(i * size, layout)));
    }

    return rows;
  }

  private static Step.Packet packet(MemorySegment row) {
    long size = row.get(JAVA_LONG, 16);
    if (size < 1 || size > NativeSwim.MAX_PACKET) {
      throw new IllegalStateException("Invalid outgoing SWIM packet length");
    }

    var data = row.get(ADDRESS, 8).reinterpret(size);
    return new Step.Packet(row.get(JAVA_LONG, 0), data.toArray(JAVA_BYTE));
  }

  private static Step.Timer timer(MemorySegment row) {
    var kind =
        switch (row.get(JAVA_INT, 0)) {
          case 0 -> Step.Kind.ASK;
          case 1 -> Step.Kind.DEADLINE;
          case 2 -> Step.Kind.EXPIRE;
          default -> throw new IllegalStateException("Unknown SWIM timer");
        };

    return new Step.Timer(
        kind,
        row.get(JAVA_LONG, 8),
        row.get(JAVA_LONG, 16),
        row.get(JAVA_LONG, 24),
        row.get(JAVA_LONG, 32),
        row.get(JAVA_LONG, 40),
        row.get(JAVA_LONG, 48));
  }

  private static Step.View view(MemorySegment row) {
    var state =
        switch (row.get(JAVA_INT, 24)) {
          case 0 -> Report.Health.ALIVE;
          case 1 -> Report.Health.SUSPECT;
          case 2 -> Report.Health.DEAD;
          case 3 -> Report.Health.LEFT;
          default -> throw new IllegalStateException("Unknown SWIM state");
        };

    var report = new Report(row.get(JAVA_LONG, 8), row.get(JAVA_LONG, 16), state);
    return new Step.View(row.get(JAVA_LONG, 0), report, row.get(JAVA_LONG, 32));
  }

  private static Optional<Step.Result> result(MemorySegment pointer) {
    if (pointer.equals(MemorySegment.NULL)) {
      return Optional.empty();
    }

    var row = pointer.reinterpret(RESULT.byteSize());
    var outcome =
        switch (row.get(JAVA_INT, 0)) {
          case 0 -> Step.Outcome.MISSED;
          case 1 -> Step.Outcome.DIRECT;
          case 2 -> Step.Outcome.RELAYED;
          default -> throw new IllegalStateException("Unknown SWIM outcome");
        };

    var via =
        outcome == Step.Outcome.RELAYED
            ? OptionalLong.of(row.get(JAVA_LONG, 72))
            : OptionalLong.empty();

    return Optional.of(
        new Step.Result(
            outcome,
            row.get(JAVA_LONG, 8),
            row.get(JAVA_LONG, 16),
            row.get(JAVA_LONG, 24),
            row.get(JAVA_LONG, 32),
            row.get(JAVA_LONG, 40),
            row.get(JAVA_LONG, 48),
            row.get(JAVA_LONG, 56),
            row.get(JAVA_LONG, 64),
            via));
  }
}
