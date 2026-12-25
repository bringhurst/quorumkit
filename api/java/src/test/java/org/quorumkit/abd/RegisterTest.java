package org.quorumkit.abd;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.util.Optional;
import java.util.concurrent.Executors;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.quorumkit.machine.Codec;

@NullMarked
class RegisterTest {
  private static final Abd SIGN = Abd.singleWriter("sign", 3, 0);
  private static final Codec<String> NAMES = Codec.utf8();

  // Bo sees Steve at only one door. What does Charlie see after Bo goes home?
  @Test
  void readFinishesAnInterruptedWrite() throws IOException {
    try (var bo = SIGN.create(1, Store.inMemory(), "Moon", NAMES);
        var charlie = SIGN.create(2, Store.inMemory(), "Moon", NAMES)) {
      var query = bo.beginRead();
      assertEquals(query.started(), bo.status().pending());
      assertThrows(IllegalStateException.class, bo::beginRead);
      assertArrayEquals(to(query, 0), to(bo.retry(), 0));

      Step<String> copy;
      try (var ada = SIGN.create(0, Store.inMemory(), "Moon", NAMES)) {
        var sale = ada.beginWrite("Steve");
        assertTrue(sale.written().isEmpty());
        var report = ada.receive(1, to(query, 0));
        assertEquals(sale.started(), ada.status().pending());
        copy = bo.receive(0, to(report, 1));
        assertTrue(copy.read().isEmpty());
        assertEquals(Status.Phase.COPY, bo.status().phase());
        assertTrue(bo.receive(0, to(report, 1)).outgoing().isEmpty());
      }

      var ack = charlie.receive(1, to(copy, 2));
      var answer = bo.receive(2, to(ack, 1)).read().orElseThrow();
      assertEquals(query.started().orElseThrow(), answer.request());
      assertEquals("Steve", answer.value());
      assertEquals(new Tag(1, 0), answer.tag());
      assertTrue(bo.receive(2, to(ack, 1)).read().isEmpty());
      assertThrows(IllegalStateException.class, () -> bo.beginWrite("Shirley"));

      var next = charlie.beginRead();
      var fromBo = bo.receive(2, to(next, 1));
      var repeat = charlie.receive(1, to(fromBo, 2));
      var saved = bo.receive(2, to(repeat, 1));
      assertEquals("Steve", charlie.receive(1, to(saved, 2)).read().orElseThrow().value());
    }
  }

  private static byte[] to(Step<String> step, int destination) {
    return step.outgoing().stream()
        .filter(packet -> packet.to() == destination)
        .findFirst()
        .orElseThrow()
        .bytes();
  }

  @Test
  void twoWritersReadTheSameCounter() throws IOException {
    var group = Abd.multiWriter("sign", 3);
    var disk = Store.inMemory();
    try (var ada = group.create(0, Store.inMemory(), "Moon", NAMES);
        var bo = group.create(1, disk, "Moon", NAMES);
        var charlie = group.create(2, Store.inMemory(), "Moon", NAMES)) {
      var first = ada.beginWrite("Steve");
      var second = bo.beginWrite("Shirley");
      assertEquals(Status.Phase.QUERY, bo.status().phase());
      assertArrayEquals(to(second, 2), to(bo.retry(), 2));

      var left = charlie.receive(0, to(first, 2));
      var right = charlie.receive(1, to(second, 2));
      var steve = ada.receive(2, to(left, 0));
      var shirley = bo.receive(2, to(right, 1));
      assertEquals(Status.Phase.COPY, bo.status().phase());
      assertArrayEquals(to(shirley, 2), to(bo.retry(), 2));

      // Charlie gets the higher tag first. Ada can still finish.
      var high = charlie.receive(1, to(shirley, 2));
      var low = charlie.receive(0, to(steve, 2));
      assertEquals(new Tag(1, 0), ada.receive(2, to(low, 0)).written().orElseThrow().tag());
      assertEquals(new Tag(1, 1), bo.receive(2, to(high, 1)).written().orElseThrow().tag());
      assertEquals(new Tag(1, 1), charlie.status().local());
    }

    assertThrows(IllegalStateException.class, () -> SIGN.reopen(1, disk, "Moon", NAMES));
    try (var back = group.reopen(1, disk, "Moon", NAMES)) {
      assertEquals(new Tag(1, 1), back.status().local());
      assertEquals(new Request(1, 2), back.beginWrite("星").started().orElseThrow());
    }
  }

  @Test
  void aRestartRejectsAReplyFromThePreviousCall() throws IOException {
    var disk = Store.inMemory();
    try (var bo = SIGN.create(1, Store.inMemory(), "Moon", NAMES)) {
      Step<String> delayed;
      try (var ada = SIGN.create(0, disk, "Moon", NAMES)) {
        var first = ada.beginWrite("星");
        var stray = to(first, 1);
        stray[0]++;
        assertTrue(bo.receive(0, stray).outgoing().isEmpty());
        assertTrue(bo.receive(2, to(first, 1)).outgoing().isEmpty());
        delayed = bo.receive(0, to(first, 1));
      }

      try (var ada = SIGN.reopen(0, disk, "Moon", NAMES)) {
        var second = ada.beginWrite("");
        assertEquals(new Request(0, 2), second.started().orElseThrow());
        assertTrue(ada.receive(1, to(delayed, 0)).written().isEmpty());
        var ack = bo.receive(0, to(second, 1));
        var receipt = ada.receive(1, to(ack, 0)).written().orElseThrow();
        assertEquals(new Tag(2, 0), receipt.tag());
        assertEquals(second.started().orElseThrow(), receipt.request());
      }
    }
  }

  @Test
  void onePeerCanFinishInOneStep() throws IOException {
    var group = Abd.singleWriter("door", 1, 0);
    var disk = Store.inMemory();
    assertThrows(IllegalStateException.class, () -> group.reopen(0, disk, "Moon", NAMES));
    try (var door = group.create(0, disk, "Moon", NAMES)) {
      assertThrows(IllegalStateException.class, () -> group.reopen(0, disk, "Moon", NAMES));
      assertThrows(IllegalArgumentException.class, () -> door.beginWrite("a".repeat(65537)));
      var step = door.beginWrite("");
      assertEquals(step.started().orElseThrow(), step.written().orElseThrow().request());
      assertTrue(step.outgoing().isEmpty());
      assertEquals("", door.beginRead().read().orElseThrow().value());
    }

    var saved = disk.load().orElseThrow();
    assertEquals(3, saved.generation());
    var bytes = saved.bytes();
    bytes[0]++;
    assertNotEquals(saved.bytes()[0], bytes[0]);

    assertThrows(IllegalStateException.class, () -> group.create(0, disk, "Moon", NAMES));
    assertThrows(IllegalStateException.class, () -> group.reopen(0, disk, "Star", NAMES));
    assertThrows(IllegalStateException.class, () -> SIGN.reopen(0, disk, "Moon", NAMES));
    try (var door = group.reopen(0, disk, "Moon", NAMES)) {
      assertEquals("", door.beginRead().read().orElseThrow().value());
    }
  }

  @Test
  void decodingRunsAfterTheSaveAndCannotReenterTheDriver() throws IOException {
    var disk = Store.inMemory();
    var group = Abd.singleWriter("door", 1, 0);

    class Names implements Codec<String> {
      Runnable decoding = () -> {};

      @Override
      public byte[] encode(String name) {
        return NAMES.encode(name);
      }

      @Override
      public String decode(byte[] bytes) {
        decoding.run();
        throw new IllegalArgumentException("Cannot read the sign");
      }
    }

    var names = new Names();
    try (var door = group.create(0, disk, "Moon", names)) {
      names.decoding = () -> assertThrows(IllegalStateException.class, door::beginRead);
      assertThrows(IllegalArgumentException.class, door::beginRead);
      assertThrows(IllegalStateException.class, door::status);
    }

    try (var door = group.reopen(0, disk, "Moon", NAMES)) {
      assertEquals(2, door.beginRead().started().orElseThrow().sequence());
    }
  }

  private static final class Uncertain extends Store {
    final Store disk = Store.inMemory();
    Runnable saving = () -> {};

    @Override
    public Optional<Image> load() throws IOException {
      return disk.load();
    }

    @Override
    public void save(Image image) throws IOException {
      saving.run();
      disk.save(image);
      if (image.generation() == 2) {
        throw new IOException("Lost response from disk");
      }
    }
  }

  @Test
  void aSaveCanSucceedAndStillThrow() throws IOException {
    var disk = new Uncertain();
    try (var peer = SIGN.create(0, disk, "Moon", NAMES)) {
      disk.saving =
          () -> {
            assertThrows(IllegalStateException.class, peer::retry);
            assertThrows(IllegalStateException.class, peer::close);
          };
      assertThrows(IOException.class, () -> peer.beginWrite("Steve"));
      assertThrows(IllegalStateException.class, peer::status);
    }

    disk.saving = () -> {};
    try (var peer = SIGN.reopen(0, disk, "Moon", NAMES)) {
      assertEquals(new Tag(1, 0), peer.status().local());
      assertEquals(2, peer.beginWrite("Shirley").started().orElseThrow().sequence());
    }
  }

  @Test
  void onePlatformThreadOwnsThePeer() throws Exception {
    try (var peer = SIGN.create(0, Store.inMemory(), "Moon", NAMES);
        var tasks = Executors.newVirtualThreadPerTaskExecutor()) {
      tasks
          .submit(() -> {
            assertThrows(IllegalStateException.class, peer::beginRead);
            assertThrows(IllegalStateException.class, peer::close);
            assertThrows(
                IllegalStateException.class, () -> SIGN.create(1, Store.inMemory(), "Moon", NAMES));
          })
          .get();
      assertEquals(Status.Phase.IDLE, peer.status().phase());
    }
  }
}
