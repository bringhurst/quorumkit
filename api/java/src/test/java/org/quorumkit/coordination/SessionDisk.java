package org.quorumkit.coordination;

import static java.nio.charset.StandardCharsets.UTF_8;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.nio.file.Path;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.function.Executable;
import org.quorumkit.raft.Raft;
import org.quorumkit.raft.Replica;

/// Alice keeps her session while the only server reopens its disk. Compare the recovered tree with
/// the state before closing, then send Alice's original request through the new leader.
@NullMarked
final class SessionDisk implements AutoCloseable, Coordination.Endpoint {
  private record Call(Tree.Command request, String reply) {}

  private final Raft group;
  private final Duration timeout;
  private Replica<Tree, Tree.Command, Tree.Reply> voter;
  final Coordination.Service service;
  private final List<Call> calls = new ArrayList<>();
  private boolean drop;

  SessionDisk(Path path, Duration timeout) throws InterruptedException {
    group = Raft.group("press").localPeer("a").directory(path);
    this.timeout = timeout;
    voter = group.bootstrap("a").open(Tree.stateMachine());
    try {
      voter.awaitLeadership(timeout);
      service = Coordination.serve(() -> voter, timeout);
    } catch (RuntimeException | Error | InterruptedException failure) {
      voter.close();
      throw failure;
    }
  }

  @Override
  public String exchange(String request, Duration remaining) throws InterruptedException {
    var reply = service.exchange(request, remaining);
    var command = Tree.stateMachine().commands().decode(request.getBytes(UTF_8));
    calls.add(new Call(command, reply));
    if (drop) {
      drop = false;
      throw new IllegalStateException("Lost reply");
    }
    return reply;
  }

  Tree.Reply lose(Executable mutation) throws InterruptedException {
    drop = true;
    var failure = assertThrows(IllegalStateException.class, mutation);
    assertEquals("Lost reply", failure.getMessage());
    var request = calls.getLast().request();
    assertEquals(Tree.Action.MUTATE, request.action());
    var saved = voter.readWithQuorum().image.sessions().get(request.session());
    if (saved == null) {
      throw new AssertionError("Missing session after a lost reply");
    }
    assertEquals(request.sequence(), saved.sequence());
    return saved.reply();
  }

  // Only Alice uses this endpoint. Bob observes the service directly, so
  // the two latest calls here must be the original mutation and its retry.
  void checkRetry(boolean expired) throws InterruptedException {
    var original = calls.get(calls.size() - 2);
    var retry = calls.getLast();
    assertEquals(original.request(), retry.request());
    if (expired) {
      assertFalse(voter.readWithQuorum().image.sessions().containsKey(retry.request().session()));
      assertNotEquals(original.reply(), retry.reply());
    } else {
      assertEquals(original.reply(), retry.reply());
    }
  }

  long cut() throws InterruptedException {
    voter.saveSnapshot();
    return voter.status().snapshotIndex();
  }

  void reopen(long cut) throws InterruptedException {
    var expected = voter.readWithQuorum().image;
    long term = voter.status().term();
    voter.close();
    voter = group.open(Tree.stateMachine());
    assertEquals(cut, voter.diagnostics().lastRestore().orElseThrow().index());

    // The opening no-op commits any suffix above the chosen cut. Compare
    // the revision, nodes, versions, owners, sequences and saved replies.
    var leader = voter.awaitLeadership(timeout);
    assertTrue(leader.term() > term);
    assertEquals(expected, leader.readWithQuorum().image);
  }

  @Override
  public void close() {
    voter.close();
  }
}
