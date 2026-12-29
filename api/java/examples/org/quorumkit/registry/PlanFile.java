package org.quorumkit.registry;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.time.DateTimeException;
import java.time.Duration;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Optional;
import java.util.TreeMap;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.raft.Membership;
import org.quorumkit.registry.Placement.Group;
import org.quorumkit.registry.Placement.Host;
import org.quorumkit.registry.Placement.Move;
import org.quorumkit.registry.Placement.Report;
import org.quorumkit.registry.Placement.Wait;
import org.quorumkit.registry.RaftFleet.Plan;
import org.quorumkit.registry.RaftFleet.Purpose;
import org.quorumkit.registry.RaftFleet.Step;

/// Which votes did we expect before and after each change? Save the original readings and the
/// operator's choice in plan order. Check both predicted lists when reading the file.
@NullMarked
final class PlanFile {
  static final int LIMIT = 8 * 1024 * 1024;
  private static final String FORMAT = "Registry.Plan1";

  private PlanFile() {}

  static byte[] encode(long generation, Plan plan, Map<String, Approval> selected)
      throws IOException {
    checkPlan(plan);

    var bytes = new ByteArrayOutputStream();
    try (var out = new DataOutputStream(bytes)) {
      out.writeUTF(FORMAT);
      out.writeUTF(plan.id());
      out.writeLong(generation);
      out.writeUTF(plan.host());
      out.writeUTF(plan.purpose().name());

      count(out, plan.hosts().size());
      for (var host : plan.hosts()) {
        out.writeUTF(host.name());
        out.writeUTF(host.zone());
        out.writeInt(host.free());
        checkSize(out);
      }

      count(out, plan.reports().size());
      for (var report : plan.reports()) {
        out.writeUTF(report.observer());
        out.writeUTF(report.host());
        out.writeUTF(report.age().toString());
        out.writeUTF(report.silence().toString());
        checkSize(out);
      }

      count(out, plan.steps().size());
      for (var step : plan.steps()) {
        writeStep(out, step);
        checkSize(out);
      }

      count(out, selected.size());
      for (var step : plan.steps()) {
        var approval = selected.get(step.advice().group().name());
        if (approval != null) {
          out.writeUTF(approval.group());
          out.writeUTF(approval.learner());
          out.writeInt(approval.losses());
          writePeers(out, approval.during());
          writePeers(out, approval.after());
          checkSize(out);
        }
      }

      checkSize(out);
    }

    return bytes.toByteArray();
  }

  // The file names each host once. Never let a second description change the zone or capacity
  // of an approved spare when we look up its name on restart.
  private static Map<String, Host> inventory(List<Host> machines) {
    var hosts = new HashMap<String, Host>();
    for (var host : machines) {
      if (hosts.put(host.name(), host) != null) {
        throw new IllegalArgumentException("Duplicate host");
      }
    }

    return hosts;
  }

  private static void checkPlan(Plan plan) {
    var hosts = inventory(plan.hosts());
    if (!hosts.containsKey(plan.host())) {
      throw new IllegalArgumentException("Unknown host");
    }

    for (var step : plan.steps()) {
      var group = step.advice().group();
      var version = step.membership().flatMap(view -> RaftFleet.confirm(group, view));
      if (!group.confirmed().equals(version) || !group.voters().containsKey(plan.host())) {
        throw new IllegalArgumentException("Check the original voter map");
      }

      if (step.advice() instanceof Move move) {
        var spare = hosts.get(move.add().name());
        if (spare == null || !move.add().equals(spare) || !move.remove().equals(plan.host())) {
          throw new IllegalArgumentException("Check the hosts in the move");
        }
      }
    }
  }

  private static void count(DataOutputStream out, int size) throws IOException {
    if (size > 65535) {
      throw new IOException("Too many items in the plan");
    }

    out.writeShort(size);
  }

  private static void checkSize(DataOutputStream out) throws IOException {
    if (out.size() > LIMIT) {
      throw new IOException("Plan exceeds 8 MiB");
    }
  }

  private static void writeStep(DataOutputStream out, Step step) throws IOException {
    var group = step.advice().group();
    out.writeUTF(group.name());
    count(out, group.voters().size());
    for (var voter : new TreeMap<>(group.voters()).entrySet()) {
      out.writeUTF(voter.getKey());
      out.writeUTF(voter.getValue());
      checkSize(out);
    }

    out.writeBoolean(step.membership().isPresent());
    if (step.membership().isPresent()) {
      var view = step.membership().get();
      out.writeUTF(view.group());
      out.writeLong(view.term());
      out.writeLong(view.appliedIndex());
      out.writeLong(view.configurationIndex());
      writePeers(out, view.voters());
      writePeers(out, view.oldVoters());
      writePeers(out, view.target().orElse(List.of()));
    }

    switch (step.advice()) {
      case Move move -> {
        out.writeUTF("move");
        out.writeUTF(move.add().name());
      }
      case Wait wait -> {
        out.writeUTF("wait");
        out.writeUTF(wait.reason());
      }
    }
  }

  private static void writePeers(DataOutputStream out, List<String> peers) throws IOException {
    count(out, peers.size());
    for (var peer : peers) {
      out.writeUTF(peer);
      checkSize(out);
    }
  }

  static ApprovedPlan decode(byte[] bytes, ApprovedPlan.Key key) throws IOException {
    try (var in = new DataInputStream(new ByteArrayInputStream(bytes))) {
      if (!in.readUTF().equals(FORMAT)
          || !in.readUTF().equals(key.id())
          || in.readLong() != key.generation()
          || key.generation() < 1) {
        throw new IOException("Unknown plan or generation");
      }

      var host = in.readUTF();
      var purpose = Purpose.valueOf(in.readUTF());
      var hosts = readList(in, () -> new Host(in.readUTF(), in.readUTF(), in.readInt()));
      var reports =
          readList(
              in,
              () ->
                  new Report(
                      in.readUTF(),
                      in.readUTF(),
                      Duration.parse(in.readUTF()),
                      Duration.parse(in.readUTF())));

      var machines = inventory(hosts);
      var steps = readList(in, () -> readStep(in, host, machines));
      var plan = new Plan(key.id(), host, purpose, hosts, reports, steps);

      var approvals = readList(in, () -> readApproval(in, plan));
      var selected = plan.selected(approvals);
      if (in.read() != -1 || !Arrays.equals(bytes, encode(key.generation(), plan, selected))) {
        throw new IOException("Unexpected data in the plan");
      }

      return new ApprovedPlan(key, plan, approvals);
    } catch (IllegalArgumentException | DateTimeException | ArithmeticException invalid) {
      throw new IOException("Invalid plan", invalid);
    }
  }

  private static Step readStep(DataInputStream in, String retiring, Map<String, Host> hosts)
      throws IOException {
    var name = in.readUTF();
    var voters = new HashMap<String, String>();
    int count = in.readUnsignedShort();
    for (int i = 0; i < count; i++) {
      if (voters.put(in.readUTF(), in.readUTF()) != null) {
        throw new IOException("Duplicate host in voter map");
      }
    }

    var view = in.readBoolean() ? Optional.of(readView(in)) : Optional.<Membership>empty();
    var enrolled = new Group(name, voters, Optional.empty());
    var group =
        new Group(name, voters, view.flatMap(answer -> RaftFleet.confirm(enrolled, answer)));

    return switch (in.readUTF()) {
      case "wait" -> new Step(new Wait(group, in.readUTF()), view);
      case "move" -> {
        var spare = hosts.get(in.readUTF());
        if (spare == null) {
          throw new IOException("Unknown spare");
        }

        yield new Step(new Move(group, retiring, spare), view);
      }
      default -> throw new IOException("Unknown plan step");
    };
  }

  private static Membership readView(DataInputStream in) throws IOException {
    var group = in.readUTF();
    long term = in.readLong();
    long applied = in.readLong();
    long index = in.readLong();
    var voters = readList(in, in::readUTF);
    var old = readList(in, in::readUTF);
    var target = readList(in, in::readUTF);

    return new Membership(
        group,
        term,
        applied,
        index,
        voters,
        old,
        target.isEmpty() ? Optional.empty() : Optional.of(target));
  }

  private static Approval readApproval(DataInputStream in, Plan plan) throws IOException {
    var approval = plan.approve(in.readUTF(), in.readUTF(), in.readInt());
    if (!approval.during().equals(readList(in, in::readUTF))
        || !approval.after().equals(readList(in, in::readUTF))) {
      throw new IOException("Check the approved voter lists");
    }

    return approval;
  }

  @FunctionalInterface
  private interface Read<T> {
    T item() throws IOException;
  }

  private static <T> List<T> readList(DataInputStream in, Read<T> read) throws IOException {
    int count = in.readUnsignedShort();
    var result = new ArrayList<T>();
    for (int i = 0; i < count; i++) {
      result.add(read.item());
    }

    return List.copyOf(result);
  }
}
