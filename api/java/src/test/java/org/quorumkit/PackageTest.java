package org.quorumkit;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.PrintWriter;
import java.io.StringWriter;
import java.net.URISyntaxException;
import java.nio.file.Path;
import java.util.spi.ToolProvider;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.quorumkit.raft.Raft;

@NullMarked
class PackageTest {
  @Test
  void raftCanRunWithoutTheCoordinationService() throws URISyntaxException {
    checkBoundary("raft", "abd|coordination|paxos");
  }

  @Test
  void paxosCanRunWithoutRaftOrCoordination() throws URISyntaxException {
    checkBoundary("paxos", "abd|raft|coordination");
  }

  @Test
  void onlyBpconCanVerifyByzantineVotes() throws URISyntaxException {
    checkBoundary("bpcon", "abd|raft|coordination|paxos");
    checkBoundary("(abd|coordination|internal|machine|paxos|raft|transport)", "bpcon");
  }

  @Test
  void aProbeCanRunWithoutAnyVoters() throws URISyntaxException {
    String others = "abd|bpcon|coordination|internal|machine|paxos|raft|transport";
    checkBoundary("swim", others);
    checkBoundary("(" + others + ")", "swim");
  }

  @Test
  void onlyTheRingCanUseRingPackets() throws URISyntaxException {
    checkBoundary("paxos(?!\\.ring\\.)", "paxos\\.ring");
  }

  @Test
  void onlyFastPaxosCanOpenDirectVoting() throws URISyntaxException {
    checkBoundary("paxos(?!\\.fast\\.)", "paxos\\.fast");
  }

  @Test
  void aRegisterCanRunWithoutALog() throws URISyntaxException {
    checkBoundary("abd", "raft|paxos|coordination");
  }

  @Test
  void packetDeliveryCanRunWithoutAProtocol() throws URISyntaxException {
    checkBoundary("transport", "abd|raft|paxos|coordination|machine|internal");
  }

  @Test
  void replayNeedsOnlyTheApplicationRule() throws URISyntaxException {
    checkBoundary("machine", "abd|raft|paxos|coordination|internal");
    checkBoundary("internal", "abd|raft|paxos|coordination|machine");
  }

  private static void checkBoundary(String sourcePackage, String forbidden)
      throws URISyntaxException {
    // Check the compiled code. A fully qualified name can cross the boundary without an import.
    var source = Raft.class.getProtectionDomain().getCodeSource();
    if (source == null || source.getLocation() == null) {
      throw new AssertionError("Cannot locate the compiled Raft classes");
    }

    var classes = Path.of(source.getLocation().toURI());
    var dependencies = new StringWriter();
    var output = new PrintWriter(dependencies);

    int status =
        ToolProvider.findFirst("jdeps")
            .orElseThrow()
            .run(
                output,
                output,
                "-q",
                "-filter:none",
                "-include",
                "org\\.quorumkit\\." + sourcePackage + "\\..*",
                "-regex",
                "org\\.quorumkit\\.(" + forbidden + ")\\..*",
                classes.toString());

    assertEquals(0, status, dependencies::toString);
    assertTrue(dependencies.toString().isBlank(), dependencies::toString);
  }
}
