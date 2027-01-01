package org.quorumkit.coordination;

import static java.nio.charset.StandardCharsets.UTF_8;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Duration;
import java.util.List;
import java.util.Optional;
import java.util.concurrent.CompletionException;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;
import org.junit.jupiter.params.ParameterizedTest;
import org.junit.jupiter.params.provider.ValueSource;
import org.quorumkit.coordination.Tree.Action;
import org.quorumkit.coordination.Tree.Command;
import org.quorumkit.coordination.Tree.Edit;
import org.quorumkit.coordination.Tree.Kind;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.Raft;

/// Session 2 registered the printer. Session 10 opened later. Verify their numeric order and the
/// exact bytes of the last reply without calling the application's JSON writer for the prediction.
@NullMarked
class TreeImageTest {
  private static final StateMachine<Tree, Command, Tree.Reply> MACHINE = Tree.stateMachine();
  private static final String ROOT =
      "{\"data\":\"\",\"version\":{\"path\":\"/\",\"created\":0,\"changed\":0},\"owner\":0}";
  private static final String IMAGE =
      """
      {"revision":10,"nodes":{
      "/":{"data":"","version":{"path":"/","created":0,"changed":0},"owner":0},
      "/a":{"data":"YQ==","version":{"path":"/a","created":4,"changed":4},"owner":2},
      "/z":{"data":"","version":{"path":"/z","created":4,"changed":4},"owner":0}},
      "sessions":{
      "2":{"sequence":6,"reply":{"result":"OK","revision":9,"path":"/","value":null,"children":[]}},
      "10":{"sequence":0,"reply":{"result":"OK","revision":10,"path":"/","value":null,"children":[]}}}}
      """
          .replace("\n", "");

  private static Tree step(Tree tree, Action action, long id, long sequence, Edit... edits) {
    return MACHINE.apply(tree, new Command(action, id, sequence, List.of(edits), "/", -1)).state();
  }

  // Renew at revisions 5 through 9. The next session then opens at 10,
  // which sorts before 2 if the writer compares decimal strings.
  private static Tree renewThroughNine(Tree tree, int sequence) {
    if (sequence > 6) {
      return tree;
    }
    return renewThroughNine(step(tree, Action.MUTATE, 2, sequence), sequence + 1);
  }

  @Test
  void orderNodesAndSessions() {
    var initial = step(MACHINE.initialState(), Action.OPEN, 0, 0);
    var opened = step(initial, Action.OPEN, 0, 0);
    var closed = step(opened, Action.CLOSE, 1, 0);
    var posted =
        step(
            closed,
            Action.MUTATE,
            2,
            1,
            new Edit(
                Kind.CREATE,
                "/z",
                "",
                Optional.empty(),
                /* ephemeral= */ false,
                /* sequential= */ false),
            new Edit(
                Kind.CREATE,
                "/a",
                "YQ==",
                Optional.empty(),
                /* ephemeral= */ true,
                /* sequential= */ false));
    var tree = step(renewThroughNine(posted, 2), Action.OPEN, 0, 0);
    var codec = MACHINE.snapshots().orElseThrow();
    assertEquals("tree/2", MACHINE.snapshotFormat().orElseThrow());
    var bytes = IMAGE.getBytes(UTF_8);
    assertArrayEquals(bytes, codec.encode(tree));
    assertEquals(tree.image, codec.decode(bytes).image);
    assertArrayEquals(bytes, codec.encode(codec.decode(bytes)));
  }

  @ParameterizedTest
  @ValueSource(strings = {"tree/1", "tree/2"})
  void preserveAnUnreadableVoter(String format, @TempDir Path directory)
      throws IOException, InterruptedException {
    // A valid Raft checksum can cover an old format or a tree with a
    // missing owner. The real service must reject either before repair.
    var tree = format.equals("tree/1") ? IMAGE : IMAGE.replace("\"owner\":2", "\"owner\":3");
    var producer =
        MACHINE.snapshotsWith(
            format, Codec.of(ignored -> tree.getBytes(UTF_8), ignored -> MACHINE.initialState()));
    var group = Raft.group("press").localPeer("a").directory(directory);
    try (var a = group.bootstrap("a").open(producer)) {
      a.awaitLeadership(Duration.ofSeconds(5));
      a.saveSnapshot();
    }
    var file = directory.resolve("quorumkit/image");
    var marker = directory.resolve("quorumkit/log/log_meta");
    var image = Files.readAllBytes(file);
    var first = Files.readAllBytes(marker);
    for (int i = 0; i < 2; ++i) {
      assertThrows(CompletionException.class, () -> group.open(MACHINE));
      assertArrayEquals(image, Files.readAllBytes(file));
      assertArrayEquals(first, Files.readAllBytes(marker));
    }
    assertThrows(CompletionException.class, () -> group.bootstrap("a").open(MACHINE));
  }

  @Test
  void rejectBrokenReferencesAndMissingFields() {
    var codec = MACHINE.snapshots().orElseThrow();
    for (var bad :
        List.of(
            IMAGE + " ",
            IMAGE + IMAGE,
            IMAGE.replace("\"revision\":10,\"nodes\"", "\"revision\":10,\"revision\":10,\"nodes\""),
            IMAGE.replace("\"/\":" + ROOT + ",", ""),
            IMAGE.replace("\"owner\":2", "\"owner\":3"),
            IMAGE.replace("\"created\":4,\"changed\":4}", "\"created\":10,\"changed\":10}"),
            IMAGE.replace("\"/a\"", "\"/absent/a\""),
            IMAGE.replace("\"/z\"", "\"/a/z\""),
            IMAGE.replace("\"path\":\"/a\"", "\"path\":\"/z\""),
            IMAGE.replace("\"created\":4", "\"created\":5"),
            IMAGE.replace("\"changed\":4", "\"changed\":11"),
            IMAGE.replace("YQ==", "YQ"),
            IMAGE.replace("\"sequence\":6", "\"sequence\":8"),
            IMAGE.replace("\"sequence\":0,", ""),
            IMAGE.replace("\"result\":\"OK\"", "\"result\":\"EXPIRED\""),
            IMAGE.replace("\"children\":[]", "\"children\":[\"/a\"]"))) {
      assertNotEquals(IMAGE, bad);
      assertThrows(IllegalArgumentException.class, () -> codec.decode(bad.getBytes(UTF_8)));
    }
  }
}
