package org.quorumkit.zab;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.IOException;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.Arrays;
import java.util.List;
import java.util.LongSummaryStatistics;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import org.apache.zookeeper.CreateMode;
import org.apache.zookeeper.KeeperException;
import org.apache.zookeeper.Watcher.Event.KeeperState;
import org.apache.zookeeper.ZooDefs.Ids;
import org.apache.zookeeper.ZooDefs.OpCode;
import org.apache.zookeeper.ZooKeeper;
import org.apache.zookeeper.data.Stat;
import org.apache.zookeeper.server.DataTree;
import org.apache.zookeeper.server.persistence.FileTxnLog;
import org.apache.zookeeper.server.persistence.FileTxnSnapLog;
import org.apache.zookeeper.server.persistence.Util;
import org.apache.zookeeper.server.quorum.QuorumPeer;
import org.apache.zookeeper.server.quorum.QuorumPeer.QuorumServer;
import org.apache.zookeeper.server.quorum.QuorumPeerConfig;
import org.apache.zookeeper.server.util.SerializeUtils;
import org.apache.zookeeper.server.util.ZxidUtils;
import org.jspecify.annotations.NullMarked;

/// Can Lean deliver the same edits that ZooKeeper wrote to disk? Take the proposals from a running
/// primary. After shutdown, compare each delivery with the transaction log and replay it in
/// ZooKeeper.
@NullMarked
final class Stock {
  private static final String PAGE = "/page";

  // A decoder that stops at the zero would lose the last three bytes of the second version.
  private static final List<String> NAMES = List.of("Dave", "Steve\0鵝", "Shirley");
  private static final List<Integer> TYPES =
      List.of(OpCode.createSession, OpCode.create, OpCode.setData, OpCode.setData);

  private Stock() {}

  private static void checkPage(int version, byte[] data, Stat stat) {
    // Opening the session takes the first zxid. Creating the page takes the second.
    if (!Arrays.equals(data, NAMES.get(version).getBytes(UTF_8))
        || stat.getVersion() != version
        || stat.getMzxid() != ZxidUtils.makeZxid(1, version + 2)) {
      throw new AssertionError("Wrong page at version " + version);
    }
  }

  private static void writePage(ZooKeeper client) throws KeeperException, InterruptedException {
    for (int version = 0; version < NAMES.size(); version++) {
      byte[] name = NAMES.get(version).getBytes(UTF_8);
      if (version == 0) {
        client.create(PAGE, name, Ids.OPEN_ACL_UNSAFE, CreateMode.PERSISTENT);
      } else {
        client.setData(PAGE, name, version - 1);
      }

      var stat = new Stat();
      checkPage(version, client.getData(PAGE, /* watch= */ false, stat), stat);
    }
  }

  private static QuorumPeer voter(Path dir) throws IOException {
    // Run Zab even with a single voter.
    QuorumPeerConfig.setStandaloneEnabled(/* enabled= */ false);

    var data = Files.createDirectory(dir.resolve("server")).toFile();
    var host = InetAddress.getLoopbackAddress();
    var local = new InetSocketAddress(host, 0);

    // ZooKeeper checks that the election and quorum ports differ before binding them.
    try (var socket = new ServerSocket(0, 1, host)) {
      var election = new InetSocketAddress(host, socket.getLocalPort());
      var group = Map.of(1L, new QuorumServer(1, local, election, local));
      return new QuorumPeer(group, data, data, 0, 3, 1, 2000, 10, 5, 5);
    }
  }

  private static void send(Path dir) throws IOException, InterruptedException, KeeperException {
    var peer = voter(dir);
    try {
      peer.start();

      var ready = new CountDownLatch(1);
      try (var client =
          new ZooKeeper(
              "localhost:" + peer.getClientPort(),
              20000,
              event -> {
                if (event.getState() == KeeperState.SyncConnected) {
                  ready.countDown();
                }
              })) {
        if (!ready.await(30, TimeUnit.SECONDS)) {
          throw new AssertionError("ZooKeeper did not open a session");
        }

        writePage(client);

        // Capture the prefix before closing the session adds one more transaction.
        var log = List.copyOf(peer.getActiveServer().getZKDatabase().getCommittedLog());
        if (log.size() != TYPES.size()) {
          throw new AssertionError("Expected four committed proposals, got " + log.size());
        }

        for (int n = 1; n <= log.size(); n++) {
          Exchange.write(dir.resolve("stock" + n), log.get(n - 1).getQuorumPacket());
        }
      }
    } finally {
      peer.shutdown();
    }

    if (!peer.join(Duration.ofSeconds(30))) {
      throw new AssertionError("ZooKeeper did not stop");
    }
  }

  private static void replay(DataTree tree, int n, byte[] delivered)
      throws IOException, KeeperException {
    var entry = SerializeUtils.deserializeTxn(delivered);
    if (tree.processTxn(entry.getHeader(), entry.getTxn()).err != 0) {
      throw new AssertionError("ZooKeeper refused delivery " + n);
    }

    if (n >= 2) {
      var stat = new Stat();
      checkPage(n - 2, tree.getData(PAGE, stat, event -> {}), stat);
    }
  }

  private static void check(Path dir) throws IOException, KeeperException {
    var logs = dir.resolve("server").resolve(FileTxnSnapLog.version + FileTxnSnapLog.VERSION);
    // Published log lengths can include preallocation and the later
    // session close. Count the replayed transaction bytes separately.
    var files = new LongSummaryStatistics();
    try (var entries = Files.newDirectoryStream(logs, "log.*")) {
      for (var file : entries) {
        var name = file.getFileName();
        if (name != null && Util.isLogFileName(name.toString())) {
          files.accept(Files.size(file));
        }
      }
    }
    var tree = new DataTree();
    var transactions = new LongSummaryStatistics();
    long start = System.nanoTime();
    try (var log = new FileTxnLog(logs.toFile());
        var disk = log.read(0)) {
      for (int n = 1; n <= TYPES.size(); n++) {
        if (n > 1 && !disk.next()) {
          throw new AssertionError("Missing transaction " + n);
        }

        long id = ZxidUtils.makeZxid(1, n);
        var header = disk.getHeader();
        var delivered = Files.readAllBytes(dir.resolve("delivered" + n));
        if (header == null
            || header.getZxid() != id
            || header.getType() != TYPES.get(n - 1)
            || !Arrays.equals(delivered, Files.readAllBytes(dir.resolve("saved" + n)))
            || !Arrays.equals(
                delivered, Util.marshallTxnEntry(header, disk.getTxn(), disk.getDigest()))) {
          throw new AssertionError("Delivery differs from ZooKeeper's log at " + n);
        }

        Exchange.read(dir.resolve("vote" + n), Exchange.notice(Exchange.ACK, id));
        Exchange.read(dir.resolve("decision" + n), Exchange.notice(Exchange.COMMIT, id));

        replay(tree, n, delivered);
        transactions.accept(delivered.length);
      }
    } finally {
      tree.shutdownWatcher();
    }

    long elapsed = System.nanoTime() - start;
    if (transactions.getCount() != TYPES.size() || files.getSum() < transactions.getSum()) {
      throw new AssertionError("Missing ZooKeeper log bytes");
    }
    Files.writeString(
        dir.resolve("replay"),
        "log_bytes="
            + files.getSum()
            + " transactions="
            + transactions.getCount()
            + " transaction_bytes="
            + transactions.getSum()
            + " replay_ns="
            + elapsed
            + "\n",
        UTF_8);
  }

  public static void main(String[] args) throws IOException, InterruptedException, KeeperException {
    var dir = Path.of(args[1]);
    switch (args[0]) {
      case "send" -> send(dir);
      case "check" -> check(dir);
      default -> throw new IllegalArgumentException("Expected send or check");
    }
  }
}
