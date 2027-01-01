package org.quorumkit.swim;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.OptionalLong;
import java.util.concurrent.Executors;
import java.util.stream.LongStream;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.condition.EnabledIfSystemProperty;
import org.quorumkit.swim.Report.Health;
import org.quorumkit.swim.Step.Kind;
import org.quorumkit.swim.Step.Outcome;
import org.quorumkit.swim.Step.Result;
import org.quorumkit.swim.Step.Timer;
import org.quorumkit.swim.Step.View;

@NullMarked
class DetectorTest {
  private static final Swim SETTINGS = new Swim(3, 10, 20, 3, 2);
  private static final Report A = new Report(1, 0, Health.ALIVE);
  private static final Report B = new Report(0, 0, Health.ALIVE);
  private static final Report C = new Report(3, 0, Health.ALIVE);

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "false")
  void theDefaultSdkHasNoDetector() {
    for (int i = 0; i < 2; i++) {
      var error =
          assertThrows(IllegalStateException.class, () -> SETTINGS.open(1, 7, 0, List.of(C)));
      assertEquals("Build with -Pswim=true", error.getMessage());
    }
  }

  // Can B go home before A opens the reply? Keep B's packet and let C's direct ACK arrive last.
  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void helperZeroAnswersTheFirstProbe() {
    try (var a = SETTINGS.open(1, 7, 0, List.of(B, C));
        var c = SETTINGS.open(3, 8, 0, List.of(A, B))) {
      long[] helpers = {0};
      var ping = a.probe(10, 3, helpers);
      helpers[0] = 3;

      var timer = ping.timers().getFirst();
      assertEquals(new Timer(Kind.ASK, 1, 3, 7, 1, 0, 13), timer);
      var direct = c.receive(11, 1, packet(ping, 3));

      Step relay;
      try (var b = SETTINGS.open(0, 9, 0, List.of(A, C))) {
        var ask = a.timeout(13, timer);
        assertEquals(List.of(new Timer(Kind.DEADLINE, 1, 3, 7, 1, 0, 20)), ask.timers());

        var retry = b.receive(14, 1, packet(ask, 0));
        var ack = c.receive(15, 0, packet(retry, 3));
        relay = b.receive(16, 3, packet(ack, 0));
      }

      Arrays.fill(packet(relay, 1), (byte) 0);
      var answer = a.receive(17, 0, packet(relay, 1));
      assertTrue(answer.timers().isEmpty());
      assertEquals(
          new Result(Outcome.RELAYED, 1, 3, 7, 1, 0, 10, 20, 17, OptionalLong.of(0)),
          answer.result().orElseThrow());

      var second = a.probe(20, 3);
      var late = a.receive(21, 3, packet(direct, 1));
      assertTrue(late.result().isEmpty());
      assertEquals(second.timers(), late.timers());
      assertTrue(a.timeout(31, timer).result().isEmpty());

      var miss = a.timeout(36, second.timers().getFirst());
      assertEquals(
          new Result(Outcome.MISSED, 1, 3, 7, 2, 0, 20, 30, 36, OptionalLong.empty()),
          miss.result().orElseThrow());
      assertEquals(List.of(new Timer(Kind.EXPIRE, 1, 3, 0, 0, 0, 56)), miss.timers());
      assertEquals(List.of(new View(1, new Report(3, 0, Health.SUSPECT), 36)), miss.changes());
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void restartAtTheSameTick() {
    var suspect = new Report(3, 0, Health.SUSPECT);
    Timer alarm;
    Timer first;
    Timer last;
    Step direct;
    Step relay;
    try (var a = SETTINGS.open(1, 7, 0, List.of(B, C));
        var b = SETTINGS.open(0, 9, 0, List.of(A, C));
        var c = SETTINGS.open(3, 8, 0, List.of(A, B))) {
      alarm = a.notice(0, suspect).timers().getFirst();
      var ping = a.probe(10, 3, 0);
      first = ping.timers().getFirst();
      direct = c.receive(11, 1, packet(ping, 3));
      var ask = a.timeout(13, first);
      last = ask.timers().getFirst();
      var retry = b.receive(14, 1, packet(ask, 0));
      var ack = c.receive(15, 0, packet(retry, 3));
      relay = b.receive(16, 3, packet(ack, 0));
    }

    // Reuse the sequence, probe start and timer ticks. Only the new
    // observer can finish its probe or expire the starting suspicion.
    try (var back = SETTINGS.open(6, 17, 0, List.of(B, suspect))) {
      var ping = back.probe(10, 3, 0);
      var early = back.timeout(13, first);
      assertTrue(early.outgoing().isEmpty());
      assertEquals(ping.timers(), early.timers());
      var waiting = back.timeout(13, ping.timers().getFirst());
      assertThrows(IllegalArgumentException.class, () -> back.receive(17, 3, packet(direct, 1)));
      assertThrows(IllegalArgumentException.class, () -> back.receive(17, 0, packet(relay, 1)));
      for (var timer : List.of(last, alarm)) {
        assertEquals(20, timer.due());
        var stale = back.timeout(20, timer);
        assertTrue(stale.result().isEmpty() && stale.changes().isEmpty());
        assertEquals(waiting.timers(), stale.timers());
      }

      assertEquals(1, direct.incarnation());
      var alive = new Report(3, direct.incarnation(), Health.ALIVE);
      assertEquals(List.of(new View(6, alive, 20)), back.notice(20, alive).changes());
      var miss = back.timeout(20, waiting.timers().getFirst());
      assertEquals(
          new Result(Outcome.MISSED, 6, 3, 17, 1, 0, 10, 20, 20, OptionalLong.empty()),
          miss.result().orElseThrow());
      assertTrue(miss.timers().isEmpty() && miss.changes().isEmpty());
    }
  }

  private static byte[] packet(Step step, long to) {
    assertEquals(1, step.outgoing().size());
    var packet = step.outgoing().getFirst();
    assertEquals(to, packet.to());
    return packet.bytes();
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void onlyTheNewIncarnationStopsTheAlarm() {
    try (var a = SETTINGS.open(1, 7, 0, List.of(B, C));
        var c = SETTINGS.open(3, 8, 0, List.of(A, B))) {
      var suspect = new Report(3, 0, Health.SUSPECT);
      var alarm = a.notice(9, suspect).timers().getFirst();
      var ping = a.probe(10, 3);
      var reply = c.receive(11, 1, packet(ping, 3));
      assertEquals(1, reply.incarnation());

      byte[] bytes = packet(reply, 1);
      assertThrows(IllegalArgumentException.class, () -> a.receive(99, 0, bytes));
      assertThrows(
          IllegalArgumentException.class,
          () -> a.receive(99, 3, Arrays.copyOf(bytes, bytes.length - 1)));
      assertThrows(IllegalArgumentException.class, () -> a.receive(99, 3, new byte[1144]));
      assertThrows(IllegalArgumentException.class, () -> a.receive(99, 3, new byte[0]));
      assertThrows(IllegalArgumentException.class, () -> a.probe(99, 0));
      assertArrayEquals(packet(ping, 3), packet(a.lastStep(), 3));
      assertEquals(List.of(new Timer(Kind.ASK, 1, 3, 7, 1, 0, 13), alarm), a.lastStep().timers());

      var back = a.receive(12, 3, bytes);
      var alive = new Report(3, 1, Health.ALIVE);
      assertTrue(back.timers().isEmpty());
      assertEquals(
          new Result(Outcome.DIRECT, 1, 3, 7, 1, 0, 10, 20, 12, OptionalLong.empty()),
          back.result().orElseThrow());
      assertEquals(List.of(new View(1, alive, 12)), back.changes());
      assertTrue(a.notice(15, suspect).changes().isEmpty());
      assertTrue(a.timeout(29, alarm).changes().isEmpty());

      var left = new Report(3, 1, Health.LEFT);
      assertEquals(List.of(new View(1, left, 30)), a.notice(30, left).changes());
      assertTrue(a.notice(31, alive).changes().isEmpty());
      assertThrows(IllegalArgumentException.class, () -> a.probe(32, 3));
    }
  }

  // The old ACK brings a refutation for incarnation 0. Missing the next probe at 0 cannot
  // start a suspicion about incarnation 1. See SWIM §§3.1 and 4.2.
  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void anOldAnswerCanBringANewReport() {
    try (var a = SETTINGS.open(1, 7, 0, List.of(C));
        var c = SETTINGS.open(3, 8, 0, List.of(A))) {
      a.notice(0, new Report(3, 0, Health.SUSPECT));
      var ping = a.probe(0, 3);
      var held = c.receive(1, 1, packet(ping, 3));
      var miss = a.timeout(10, ping.timers().getFirst());
      assertEquals(20, miss.timers().getFirst().due());

      var second = a.probe(10, 3);
      var late = a.receive(11, 3, packet(held, 1));
      assertTrue(late.result().isEmpty());
      assertEquals(List.of(new View(1, new Report(3, 1, Health.ALIVE), 11)), late.changes());
      assertEquals(List.of(second.timers().getFirst()), late.timers());

      var end = a.timeout(20, late.timers().getFirst());
      assertEquals(Outcome.MISSED, end.result().orElseThrow().outcome());
      assertEquals(0, end.result().orElseThrow().incarnation());
      assertTrue(end.changes().isEmpty());
      assertTrue(end.timers().isEmpty());
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void aPlainAckLeavesTheSuspicionAlone() {
    var quiet = new Swim(3, 10, 20, 3, 0);
    try (var a = quiet.open(1, 7, 0, List.of(C))) {
      var alarm = a.notice(9, new Report(3, 0, Health.SUSPECT)).timers().getFirst();
      var ping = a.probe(10, 3);
      assertEquals(55, packet(ping, 3).length);

      // Encode a SWIM1 ACK independently of the detector. The last field names C.
      var ack = ByteBuffer.allocate(55);
      ack.put(new byte[] {'S', 'W', 'I', 'M', '1'}).putLong(3).put((byte) 2).put((byte) 0);
      ack.putLong(1).putLong(1).putLong(7).putLong(1).putLong(3);

      var back = a.receive(12, 3, ack.array());
      assertEquals(Outcome.DIRECT, back.result().orElseThrow().outcome());
      assertEquals(List.of(alarm), back.timers());
      assertTrue(back.changes().isEmpty());

      var expired = a.timeout(29, alarm);
      assertEquals(List.of(new View(1, new Report(3, 0, Health.DEAD), 29)), expired.changes());
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void everyTimerAndTheLastReportFit() {
    var rows = new ArrayList<Report>();
    for (int i = 0; i < 512; i++) {
      rows.add(new Report(i, -1L - i, Health.SUSPECT));
    }

    var full = new Swim(3, 10, 20, 3, 64);
    try (var a = full.open(-1, -1, 5, rows)) {
      rows.add(new Report(512, 0, Health.ALIVE));
      assertThrows(IllegalArgumentException.class, () -> full.open(-1, -1, 5, rows));
      rows.clear();

      var start = a.lastStep();
      assertEquals(512, start.changes().size());
      assertEquals(
          new View(-1, new Report(511, -512, Health.SUSPECT), 5), start.changes().getLast());
      assertEquals(512, start.timers().size());
      assertEquals(new Timer(Kind.EXPIRE, -1, 0, 0, 0, -1, 25), start.timers().getFirst());
      assertThrows(UnsupportedOperationException.class, start.changes()::clear);
      assertThrows(UnsupportedOperationException.class, start.timers()::clear);

      assertThrows(IllegalArgumentException.class, () -> a.probe(5, 0, new long[17]));
      assertThrows(IllegalArgumentException.class, () -> a.timeout(4, start.timers().getFirst()));
      assertThrows(ArithmeticException.class, () -> a.probe(-10, 0));
      assertEquals(start, a.lastStep());

      var helpers = LongStream.rangeClosed(1, 16).toArray();
      var ping = a.probe(6, 0, helpers);
      assertEquals(513, ping.timers().size());
      assertEquals(-1, ping.timers().getFirst().boot());
      assertThrows(UnsupportedOperationException.class, ping.outgoing()::clear);

      var ask = a.timeout(9, ping.timers().getFirst());
      assertEquals(16, ask.outgoing().size());
      for (int i = 0; i < helpers.length; i++) {
        assertEquals(helpers[i], ask.outgoing().get(i).to());
        assertEquals(i < 2 ? 72 : 55, ask.outgoing().get(i).bytes().length);
      }

      var miss = a.timeout(16, ask.timers().getFirst());
      assertEquals(-1, miss.result().orElseThrow().incarnation());
      assertEquals(start.timers(), miss.timers());

      for (int i = 0; i < 64; i++) {
        a.timeout(25, start.timers().get(i));
        rows.add(new Report(i, 0, Health.ALIVE));
      }

      rows.add(new Report(-1, 0, Health.ALIVE));
      try (var receiver = full.open(64, 1, 0, rows)) {
        var bytes = packet(a.probe(26, 64), 64);
        assertEquals(1143, bytes.length);
        var seen = receiver.receive(27, -1, bytes);
        assertEquals(64, seen.changes().size());
        assertEquals(new View(64, new Report(63, -64, Health.DEAD), 27), seen.changes().getLast());
      }
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void invalidSettingsAndClockExhaustion() {
    try (var alone = SETTINGS.open(1, 7, 0, List.of())) {
      assertTrue(alone.lastStep().changes().isEmpty());
      assertThrows(IllegalArgumentException.class, () -> alone.probe(0, 3));
    }

    assertThrows(IllegalArgumentException.class, () -> SETTINGS.open(1, 7, 0, List.of(A)));
    assertThrows(IllegalArgumentException.class, () -> SETTINGS.open(1, 7, 0, List.of(C, C)));
    assertThrows(
        IllegalArgumentException.class, () -> new Swim(3, 8, 20, 3, 2).open(1, 7, 0, List.of(C)));
    assertThrows(
        IllegalArgumentException.class, () -> new Swim(3, 10, 20, -1, 2).open(1, 7, 0, List.of(C)));
    assertThrows(
        IllegalArgumentException.class, () -> new Swim(3, 10, 20, 3, 65).open(1, 7, 0, List.of(C)));

    var suspect = new Report(3, 9, Health.SUSPECT);
    assertThrows(ArithmeticException.class, () -> SETTINGS.open(1, 7, -20, List.of(suspect)));

    try (var a = SETTINGS.open(1, 7, -21, List.of(suspect))) {
      var alarm = a.lastStep().timers().getFirst();
      assertEquals(-1, alarm.due());
      assertThrows(
          IllegalArgumentException.class,
          () -> a.timeout(-1, new Timer(Kind.EXPIRE, 1, 3, 7, 0, 9, -1)));
      assertEquals(Health.DEAD, a.timeout(-1, alarm).changes().getFirst().report().state());
    }
  }

  @Test
  @EnabledIfSystemProperty(named = "quorumkit.swim", matches = "true")
  void onlyTheOpeningPlatformThreadCanUseOrCloseTheDetector() throws Exception {
    Detector closed;
    try (var a = SETTINGS.open(1, 7, 0, List.of(C));
        var workers = Executors.newSingleThreadExecutor();
        var virtual = Executors.newVirtualThreadPerTaskExecutor()) {
      virtual
          .submit(() ->
              assertThrows(IllegalStateException.class, () -> SETTINGS.open(1, 7, 0, List.of(C))))
          .get();

      workers
          .submit(() -> {
            assertThrows(IllegalStateException.class, a::lastStep);
            assertThrows(IllegalStateException.class, () -> a.probe(0, 3));
            assertThrows(IllegalStateException.class, a::close);
          })
          .get();

      assertEquals(3, a.probe(0, 3).outgoing().getFirst().to());
      closed = a;
    }

    closed.close();
    assertThrows(IllegalStateException.class, closed::lastStep);
    assertThrows(IllegalStateException.class, () -> closed.probe(10, 3));
  }
}
