package org.quorumkit.registry;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.Codec;
import org.quorumkit.machine.StateMachine;
import org.quorumkit.raft.SimulatedNetwork;
import org.quorumkit.raft.Simulation;

/// Which voter remembers the seal? Run the district's metadata logs on one virtual clock. The
/// recorder drives the data disks separately and asks each group for its applied journal.
@NullMarked
public final class Metadata implements AutoCloseable {
  private final SimulatedNetwork network = new SimulatedNetwork();
  private final Map<String, Simulation<String, String, String>> groups = new LinkedHashMap<>();

  private Metadata() {}

  private void start() {
    var machine =
        StateMachine.returningNewState(
                "", Codec.utf8(), (prior, entry) -> prior.isEmpty() ? entry : prior + "|" + entry)
            .snapshotsWith("metadata/1", Codec.utf8());

    // The coordinator can elect another leader during the outage on C.
    for (var name : List.of("7", "8", "9", "10", "11", "12", "13")) {
      var third = usesSpareVoter(name) ? "m" : "c";
      var plan = Simulation.group(name).voters("a", "b", third).seed(42);
      groups.put(name, plan.openOn(network, machine));
    }
  }

  private static boolean usesSpareVoter(String name) {
    return name.equals("7") || name.equals("13");
  }

  private void cut() {
    groups.forEach((name, group) -> {
      if (!usesSpareVoter(name)) {
        group.isolate("c");
      }
    });
  }

  private String execute(String line) throws InterruptedException {
    var fields = line.split(" ", 3);
    var verb = fields[0];
    var group = groups.get(fields[1]);
    if (group == null) {
      throw new IllegalArgumentException("Unknown group");
    }

    switch (verb) {
      case "cut" -> cut();
      case "heal" -> groups.values().forEach(Simulation::healNetwork);
      case "crash" -> group.crash(group.awaitLeader());
      case "put", "read", "snapshot" -> {}
      default -> throw new IllegalArgumentException(line);
    }

    var leader = group.awaitLeader();
    var peer = leader.localPeer();
    var term = leader.requireLeadership();
    var result = verb.equals("put") ? term.submit(fields[2]) : term.readWithQuorum();

    if (verb.equals("snapshot")) {
      leader.saveSnapshot();
      group.crash(leader);
      var restored = group.restart(peer).readLocal();
      if (!result.equals(restored)) {
        throw new IllegalStateException("Snapshot lost a committed entry");
      }
    }

    return peer + " " + term.term() + " " + result;
  }

  @Override
  public void close() {
    groups.values().forEach(Simulation::close);
  }

  @SuppressWarnings("SystemOut") // The recorder reads one applied journal per request.
  public static void main(String[] args) throws IOException, InterruptedException {
    try (var service = new Metadata();
        var input = new BufferedReader(new InputStreamReader(System.in, UTF_8))) {
      service.start();
      while (true) {
        var request = input.readLine();
        if (request == null || request.equals("end")) {
          return;
        }

        System.out.println(service.execute(request));
      }
    }
  }
}
