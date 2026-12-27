package org.quorumkit.zab;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.IOException;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.HashMap;
import org.apache.jute.BinaryInputArchive;
import org.apache.jute.BinaryOutputArchive;
import org.apache.zookeeper.ZooDefs.OpCode;
import org.apache.zookeeper.server.Request;
import org.apache.zookeeper.server.quorum.Leader;
import org.apache.zookeeper.server.quorum.QuorumPacket;
import org.apache.zookeeper.server.quorum.QuorumPeer.QuorumServer;
import org.apache.zookeeper.server.quorum.flexible.QuorumMaj;
import org.apache.zookeeper.server.util.SerializeUtils;
import org.apache.zookeeper.server.util.ZxidUtils;
import org.apache.zookeeper.txn.SetDataTxn;
import org.apache.zookeeper.txn.TxnHeader;
import org.jspecify.annotations.NullMarked;

/// Which edits can A commit with replies from B and C? Send two ZooKeeper proposals to Lean. Read
/// the packets back with Jute and count the same voters with ZooKeeper's proposal tracker.
@NullMarked
final class Exchange {
  private static final int EPOCH = 0x10203040;
  private static final int ACK = 3;
  private static final int COMMIT = 4;

  private Exchange() {}

  private static Leader.Proposal proposal(int counter) {
    long zxid = ZxidUtils.makeZxid(EPOCH, counter);
    var header = new TxnHeader(42, counter, zxid, 1234, OpCode.setData);
    var edit = new SetDataTxn("/page/7", (counter == 1 ? "" : "Steve\0月").getBytes(UTF_8), counter);
    var request = new Request(42, counter, OpCode.setData, header, edit, zxid);

    return new Leader.PureRequestProposal(request);
  }

  private static QuorumPacket notice(int type, long zxid) {
    var packet = new QuorumPacket();
    packet.setType(type);
    packet.setZxid(zxid);
    return packet;
  }

  private static void write(Path file, QuorumPacket packet) throws IOException {
    try (var out = Files.newOutputStream(file)) {
      BinaryOutputArchive.getArchive(out).writeRecord(packet, "packet");
    }
  }

  private static QuorumPacket read(Path file, QuorumPacket expected) throws IOException {
    try (var in = Files.newInputStream(file)) {
      var packet = new QuorumPacket();
      BinaryInputArchive.getArchive(in).readRecord(packet, "packet");

      if (packet.getType() != expected.getType()
          || packet.getZxid() != expected.getZxid()
          || !Arrays.equals(packet.getData(), expected.getData())
          || packet.getAuthinfo() != null
          || in.read() != -1) {
        throw new AssertionError("Wrong Jute record in " + file);
      }

      return packet;
    }
  }

  private static QuorumMaj voters(int count) {
    var peers = new HashMap<Long, QuorumServer>();
    for (long id = 1; id <= count; id++) {
      var address = new InetSocketAddress(InetAddress.getLoopbackAddress(), 2000 + (int) id);
      peers.put(id, new QuorumServer(id, address));
    }

    return new QuorumMaj(peers);
  }

  private static void send(Path dir) throws IOException {
    if (!Leader.getPacketType(ACK).equals("ACK")
        || !Leader.getPacketType(COMMIT).equals("COMMIT")) {
      throw new AssertionError("Check ZooKeeper's packet types");
    }

    for (int n = 1; n <= 2; n++) {
      var change = proposal(n);
      write(dir.resolve("proposal" + n), change.getQuorumPacket());
      write(dir.resolve("ack" + n), notice(ACK, change.getZxid()));
      write(dir.resolve("commit" + n), notice(COMMIT, change.getZxid()));
    }

    // Name the second proposal on the packet and the first in TxnHeader.
    var mixed = proposal(1).getQuorumPacket();
    mixed.setZxid(proposal(2).getZxid());
    write(dir.resolve("mixed"), mixed);

    write(dir.resolve("last"), notice(ACK, ZxidUtils.makeZxid(0x7fffffff, 0xfffffffeL)));
  }

  private static void check(Path dir, int n) throws IOException {
    var expected = proposal(n);
    var sent = read(dir.resolve("issued" + n), expected.getQuorumPacket());
    var entry = SerializeUtils.deserializeTxn(sent.getData());
    if (!entry.getHeader().equals(expected.getRequest().getHdr())
        || !entry.getTxn().equals(expected.getRequest().getTxn())
        || !Arrays.equals(sent.getData(), Files.readAllBytes(dir.resolve("printed" + n)))) {
      throw new AssertionError("Wrong transaction at " + n);
    }

    long id = entry.getHeader().getZxid();
    var change = new Leader.Proposal(sent);
    change.addQuorumVerifier(voters(3));

    read(dir.resolve("reply" + n), notice(ACK, id));
    change.addAck(2L);
    change.addAck(2L);
    if (change.hasAllQuorums()) {
      throw new AssertionError("B voted twice");
    }

    change.addAck(3L);
    if (!change.hasAllQuorums()) {
      throw new AssertionError("B and C saved the edit");
    }

    read(dir.resolve("committed" + n), notice(COMMIT, id));
  }

  // Try every subset. Include an outsider and send each ACK twice.
  private static void checkVotes(Path dir, int size) throws IOException {
    var group = voters(size);
    var commits = Files.readAllBytes(dir.resolve("votes" + size));
    if (commits.length != 1 << (size + 1)) {
      throw new AssertionError("Missing vote sets for " + size);
    }

    for (int mask = 0; mask < commits.length; mask++) {
      var change = proposal(1);
      change.addQuorumVerifier(group);
      for (int bit = 0; bit <= size; bit++) {
        if ((mask & (1 << bit)) != 0) {
          change.addAck(bit + 1L);
          change.addAck(bit + 1L);
        }
      }

      if (commits[mask] != (change.hasAllQuorums() ? 1 : 0)) {
        throw new AssertionError("Disagree on voters " + mask + " for group of " + size);
      }
    }
  }

  public static void main(String[] args) throws IOException {
    var dir = Path.of(args[1]);
    switch (args[0]) {
      case "send" -> send(dir);
      case "check" -> {
        check(dir, 1);
        check(dir, 2);

        for (int size = 1; size <= 5; size++) {
          checkVotes(dir, size);
        }
      }
      default -> throw new IllegalArgumentException("Expected send or check");
    }
  }
}
