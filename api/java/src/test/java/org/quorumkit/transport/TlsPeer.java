package org.quorumkit.transport;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.time.Duration;
import org.jspecify.annotations.NullMarked;

/// Who answers on C's old port? Give each test peer its own key and certificate. Write the approved
/// addresses and pins to each peer's directory before opening the listeners.
@NullMarked
record TlsPeer(String name, Path keys, String certificate, int port) {
  static ServerSocket reserve() throws IOException {
    var loopback = InetAddress.getByAddress(new byte[] {127, 0, 0, 1});
    return new ServerSocket(0, 1, loopback);
  }

  static TlsPeer create(Path home, String label, String name, int port)
      throws IOException, InterruptedException {
    var keys = Files.createDirectories(home.resolve(label));
    var certificate = label + ".pem";
    var identity =
        new ProcessBuilder(
                "openssl",
                "req",
                "-new",
                "-x509",
                "-newkey",
                "ML-DSA-65",
                "-noenc",
                "-days",
                "1",
                "-subj",
                "/CN=" + label,
                "-addext",
                "basicConstraints=CA:FALSE",
                "-keyout",
                "identity.key",
                "-out",
                certificate)
            .directory(keys.toFile())
            .redirectError(ProcessBuilder.Redirect.INHERIT)
            .start();

    try {
      assertTrue(identity.waitFor(Duration.ofSeconds(5)));
      assertEquals(0, identity.exitValue());
    } finally {
      identity.destroyForcibly();
    }

    return new TlsPeer(name, keys, certificate, port);
  }

  static void enroll(TlsPeer... peers) throws IOException {
    var roster = new StringBuilder();
    for (var peer : peers) {
      roster.append("127.0.0.1 ").append(peer.port).append(' ');
      roster.append(peer.certificate).append(' ').append(peer.name).append('\n');
    }

    for (var local : peers) {
      for (var peer : peers) {
        if (!peer.equals(local)) {
          Files.copy(
              peer.keys.resolve(peer.certificate),
              local.keys.resolve(peer.certificate),
              StandardCopyOption.REPLACE_EXISTING);
        }
      }

      Files.writeString(local.keys.resolve("peers"), roster);
    }
  }
}
