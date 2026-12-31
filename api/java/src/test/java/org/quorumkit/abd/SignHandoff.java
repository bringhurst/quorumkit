package org.quorumkit.abd;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.Codec;

/// Can A read the name B sent just before the Rust process exited? First deliver B's last copy.
/// Read it back through both doors. Leave a new copy in flight for the Python reader.
@NullMarked
final class SignHandoff {
  private SignHandoff() {}

  private static byte[] packet(Step<byte[]> step, int to) {
    var outgoing = step.outgoing();
    if (outgoing.size() != 1 || outgoing.getFirst().to() != to) {
      throw new AssertionError("Expected one packet for door " + to);
    }

    return outgoing.getFirst().bytes();
  }

  public static void main(String[] args) throws IOException {
    var group = Abd.multiWriter("doors", 2);
    var initial = "Gale".getBytes(UTF_8);
    var bytes = Codec.of(byte[]::clone, byte[]::clone);

    // Run a single copy or query as door A. The next process must
    // recover the value from this directory before it can answer.
    if (args.length == 1 && args[0].equals("serve")) {
      try (var disk = new FileStore(Path.of("first"));
          var a = group.reopen(0, disk, initial, bytes)) {
        var step = a.receive(1, Files.readAllBytes(Path.of("request")));
        Files.write(Path.of("response"), packet(step, 1));
      }
      return;
    }

    try (var first = new FileStore(Path.of("first"));
        var second = new FileStore(Path.of("second"));
        var a = group.reopen(0, first, initial, bytes);
        var b = group.reopen(1, second, initial, bytes)) {
      var last = a.receive(1, Files.readAllBytes(Path.of("large-copy")));
      if (b.receive(0, packet(last, 1)).written().isPresent()) {
        throw new AssertionError("A write completed after restart");
      }

      var query = a.beginRead();
      var report = b.receive(0, packet(query, 1));
      var copy = a.receive(1, packet(report, 0));
      var ack = b.receive(0, packet(copy, 1));
      var read = a.receive(1, packet(ack, 0)).read().orElseThrow();

      var expected = new byte[65536];
      Arrays.fill(expected, (byte) -1);
      if (!read.request().equals(new Request(0, 3))
          || !read.tag().equals(new Tag(4, 1))
          || !Arrays.equals(expected, read.value())) {
        throw new AssertionError("Lost B's write during the handoff");
      }

      var ask = b.beginWrite(new byte[0]);
      var reply = a.receive(1, packet(ask, 0));
      var next = b.receive(0, packet(reply, 1));
      Files.write(Path.of("empty-copy"), packet(next, 0));
    }
  }
}
