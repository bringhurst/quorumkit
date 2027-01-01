package org.quorumkit.raft;

import static java.nio.charset.StandardCharsets.UTF_8;

import com.google.errorprone.annotations.CanIgnoreReturnValue;
import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.Optional;
import java.util.OptionalLong;
import java.util.function.Consumer;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.internal.NativeHandle;
import org.quorumkit.internal.SnapshotSlots;
import org.quorumkit.internal.TransferSlots;
import org.quorumkit.machine.Codec;

/// One downcall runs one event. Copy the answer before the next call. This keeps application code,
/// exceptions and transport callbacks out of the native stack.
@NullMarked
final class NativeDriver implements AutoCloseable {
  // Match the native peer's one-packet snapshot profile.
  static final int MAX_SNAPSHOT_BYTES = 64 * 1024 * 1024;
  static final int MAX_COMMAND_BYTES = 64 * 1024 * 1024;
  static final int MAX_PACKET_BYTES = 68 * 1024 * 1024;

  // Match RequestKind in quorumkit/raft/driver.hpp.
  enum RequestKind {
    PRE_VOTE,
    VOTE,
    APPEND,
    SNAPSHOT,
    TRANSFER
  }

  // Operation numbers in bridge.cpp.
  enum Op {
    OPEN(0),
    TICK(1),
    SUBMIT(2),
    READ(3),
    CHECK_READ(4),
    CANCEL_READ(5),
    RECEIVE(6),
    COMPLETE(7),
    SNAPSHOT(8),
    VOTERS(9),
    TRANSFER(10),
    RESTART(11),
    READ_MEMBERSHIP(12),
    CHECK_APPLIED(13),
    PREPARED(14),
    PLAN_SNAPSHOT(15),
    PUBLISH_CAPTURE(16),
    REQUEST_CAPTURE(17),
    PACE_SNAPSHOT_TRANSFERS(18);

    final int code;

    Op(int code) {
      this.code = code;
    }
  }

  private final NativeHandle handle = NativeHandle.raft();

  @Override
  public void close() {
    handle.close();
  }

  Optional<NativeHandle.Cut> pin(NativeHandle.Export job) {
    return handle.pin(job);
  }

  Response call(long now, Op op, Request request) {
    return new Response(new Cursor(handle.call(op.code, now, request.toByteArray())));
  }

  static SnapshotPlan.Action action(int code) {
    var actions = SnapshotPlan.Action.values();
    if (code < 1 || code > actions.length) {
      throw new IllegalStateException("Unknown snapshot plan");
    }
    return actions[code - 1];
  }

  private static Request policy(SnapshotPolicy policy, SnapshotPolicy.Check check) {
    var request =
        new Request()
            .number(policy.maxLogEntries().orElse(0))
            .number(policy.maxLogBytes().orElse(0))
            .number(policy.maxAge().map(Duration::toMillis).orElse(0L))
            .number(policy.minGap());
    request.write(
        switch (check) {
          case ROUTINE -> 0;
          case MANUAL -> 1;
          case PRESSURE -> 2;
        });
    return request;
  }

  void stopOwner() {
    handle.stopOwner();
  }

  void shareTransfers(TransferSlots slots, boolean incoming) {
    handle.shareTransfers(slots, incoming);
  }

  Runnable holdTransfer(long id) {
    return handle.holdTransfer(id);
  }

  boolean paceSnapshotTransfers(long now, SnapshotPool.Rate rate) {
    var request = new Request().number(rate.bytesPerSecond()).number(rate.burstBytes());
    var input =
        new Cursor(handle.call(Op.PACE_SNAPSHOT_TRANSFERS.code, now, request.toByteArray()));
    boolean accepted =
        switch (input.tag()) {
          case 0 -> false;
          case 1 -> true;
          default -> throw new IllegalStateException("Unknown snapshot transfer rate result");
        };
    input.end();
    return accepted;
  }

  SnapshotPlan planSnapshot(long now, SnapshotPolicy policy, SnapshotPolicy.Check check) {
    var request = policy(policy, check);
    var input = new Cursor(handle.call(Op.PLAN_SNAPSHOT.code, now, request.toByteArray()));
    return input.snapshotPlan();
  }

  SnapshotInterest requestCapture(
      long now, long minimum, String group, SnapshotInterest.Scope scope) {
    var request = new Request().number(minimum);
    var input = new Cursor(handle.call(Op.REQUEST_CAPTURE.code, now, request.toByteArray()));
    var place =
        switch (input.tag()) {
          case 1 -> SnapshotInterest.Place.BEHIND;
          case 2 -> SnapshotInterest.Place.COVERED;
          case 3 -> SnapshotInterest.Place.JOIN;
          case 4 -> SnapshotInterest.Place.DEFER;
          case 5 -> SnapshotInterest.Place.READY;
          default -> throw new IllegalStateException("Unknown snapshot request result");
        };
    long term = input.number();
    long index = input.number();
    long target = input.number();
    long wanted = input.number();
    input.end();

    // Keep the original target even when the owner needs a newer cut
    // for another caller. The wait itself owns no lease on the voter.
    Optional<SnapshotInterest.Wait> pending =
        switch (place) {
          case BEHIND, COVERED -> Optional.empty();
          case JOIN, DEFER, READY -> Optional.of(new SnapshotInterest.Wait(scope, target));
        };
    return new SnapshotInterest(
        place,
        index == 0 ? Optional.empty() : Optional.of(new CommitPosition(group, term, index)),
        wanted == 0 ? OptionalLong.empty() : OptionalLong.of(wanted),
        pending);
  }

  SnapshotSlots.Offer reserveCapture(
      SnapshotSlots pool, SnapshotPool.Request options, long now, long poolMillis, long deadline) {
    var request =
        policy(options.policy(), options.check())
            .number(options.maxStateBytes())
            .number(options.hostBytes())
            .number(options.growthBytes())
            .number(options.blockBytes())
            .number(options.minimum())
            .number(deadline);
    request.write(options.freeBytes().isPresent() ? 1 : 0);
    options.freeBytes().ifPresent(request::number);
    request.number(poolMillis);
    request.write(options.grace().isPresent() ? 1 : 0);
    options
        .grace()
        .ifPresent(
            grace -> request.number(grace.maxDelay().toMillis()).number(grace.maxLogBytes()));
    return handle.reserveCapture(pool, now, request.toByteArray());
  }

  void releaseCapture() {
    handle.releaseCapture();
  }

  // A new engine starts its own record even when the simulator reuses a disk.
  static final class Reports {
    final SnapshotSaves.Log saves = new SnapshotSaves.Log();
    volatile Installations installs = Installations.empty();
    volatile SnapshotTransfers transfers = SnapshotTransfers.empty();

    Response response(Cursor input) {
      if (input.take(8)) {
        transfers = input.transfers();
      }
      if (input.take(6)) {
        throw new IllegalStateException(input.text());
      }
      return new Response(input);
    }

    void receive(ByteBuffer buffer) {
      var input = new Cursor(buffer);
      if (!input.take(5)) {
        return;
      }

      installs = input.installs(installs);
      if (input.take(6)) {
        throw new IllegalStateException(input.text());
      }
    }
  }

  record Prepared<S>(S state, Diagnostics.Image image) {}

  record Turn<S>(Response response, Optional<Prepared<S>> candidate) {}

  // The image belongs to a single owner event. Decode the private candidate
  // between calls. If decoding fails, closing the handle discards the offer.
  <S> Turn<S> step(
      long now,
      Op op,
      Request request,
      Optional<Codec<S>> reader,
      Consumer<Diagnostics.Image> progress,
      Reports reports) {
    var buffer = handle.call(op.code, now, request.toByteArray());
    if (op == Op.SNAPSHOT || op == Op.PUBLISH_CAPTURE) {
      var input = new Cursor(buffer);
      boolean stopped = input.flag();
      reports.saves.add(input.save());
      if (stopped) {
        throw new IllegalStateException(input.text());
      }
      return new Turn<>(reports.response(input), Optional.empty());
    }

    if (op == Op.RECEIVE) {
      reports.receive(buffer);
    }
    var input = new Cursor(buffer);
    if (!input.take(4)) {
      return new Turn<>(reports.response(input), Optional.empty());
    }

    long ticket = input.number();
    var cut = new Diagnostics.Position(input.number(), input.number());
    boolean install = input.flag();
    progress.accept(new Diagnostics.Image(cut, install, Diagnostics.Step.CHECK));
    var state = reader.orElseThrow().decode(input.snapshot());

    // PREPARED consumes the ticket and can publish before failing. Leave the previous
    // driver view available until the complete reply has been copied.
    try {
      var result = handle.call(Op.PREPARED.code, now, new Request().number(ticket).toByteArray());
      if (install) {
        reports.receive(result);
      }

      var response = reports.response(new Cursor(result));
      var image = new Diagnostics.Image(cut, install, Diagnostics.Step.ACTIVATE);
      return new Turn<>(response, Optional.of(new Prepared<>(state, image)));
    } catch (RuntimeException | Error failure) {
      progress.accept(new Diagnostics.Image(cut, install, Diagnostics.Step.FAILED));
      throw failure;
    }
  }

  /// Write the fields that `api/java/native/raft/bridge.cpp` reads for one operation. Integers use
  /// network byte order. A string carries its byte count and a final payload uses the rest.
  static final class Request extends ByteArrayOutputStream {
    Request() {}

    // A reserved snapshot pays for one request buffer of this exact size.
    // Skip the default allocation and the usual doubling on growth.
    Request(byte[] state) {
      super(state.length);
      writeBytes(state);
    }

    @CanIgnoreReturnValue
    Request number(long value) {
      writeBytes(ByteBuffer.allocate(Long.BYTES).putLong(value).array());
      return this;
    }

    @CanIgnoreReturnValue
    Request count(int value) {
      writeBytes(ByteBuffer.allocate(Integer.BYTES).putInt(value).array());
      return this;
    }

    Request text(String value) {
      var bytes = value.getBytes(UTF_8);
      return count(bytes.length).payload(bytes);
    }

    @CanIgnoreReturnValue
    Request peers(List<String> peers) {
      count(peers.size());
      peers.forEach(this::text);
      return this;
    }

    @CanIgnoreReturnValue
    Request payload(byte[] bytes) {
      writeBytes(bytes);
      return this;
    }
  }

  /// Read the common header once. Leave the cursor at the first application event so the engine can
  /// apply commands in order and then dispatch the outgoing packets.
  static final class Response {
    // Bridge::Code distinguishes a stale approval from a busy leader.
    static final int STALE_MEMBERSHIP = 3;
    static final int SNAPSHOT_FULL = 7;

    final Cursor events;
    final int code;
    final String error;
    final long id;
    final byte[] reply;
    final Status status;
    final long deadline;
    final Diagnostics.LogProgress log;

    private Response(Cursor input) {
      events = input;
      code = events.tag();
      if (code < 0 || (code > STALE_MEMBERSHIP && code != SNAPSHOT_FULL)) {
        throw new IllegalStateException("Unknown Raft event result");
      }
      error = events.text();
      id = events.number();
      reply = events.bytes();
      status = events.status();
      deadline = events.number();
      log =
          new Diagnostics.LogProgress(
              position(events.number(), status.snapshotIndex()),
              position(events.number(), status.lastIndex()),
              status.commitIndex(),
              status.appliedIndex());
    }

    private static Optional<Diagnostics.Position> position(long term, long index) {
      return index == 0 ? Optional.empty() : Optional.of(new Diagnostics.Position(term, index));
    }

    Membership membership() {
      var input = new Cursor(ByteBuffer.wrap(reply));
      var result =
          new Membership(
              input.text(),
              input.number(),
              input.number(),
              input.number(),
              input.peers(),
              input.peers(),
              Optional.of(input.peers()).filter(peers -> !peers.isEmpty()));
      input.end();
      return result;
    }
  }

  static final class Cursor {
    private final ByteBuffer input;

    Cursor(ByteBuffer input) {
      this.input = input;
    }

    private Status status() {
      var role =
          switch (tag()) {
            case 0 -> Status.Role.FOLLOWER;
            case 1 -> Status.Role.CANDIDATE;
            case 2 -> Status.Role.LEADER;
            default -> throw new IllegalStateException("Unknown replica role");
          };

      return new Status(
          role,
          number(),
          Optional.of(text()).filter(s -> !s.isEmpty()),
          number(),
          number(),
          number(),
          number(),
          number(),
          flag(),
          flag(),
          flag(),
          peers(),
          peers());
    }

    private SnapshotPlan snapshotPlan() {
      var trigger = action(tag());
      long alarm = number();
      long baseTerm = number();
      long base = number();
      long applied = number();
      long tipTerm = number();
      long tip = number();
      if (base < 0 || applied < base || tip < applied) {
        throw new IllegalStateException("Inconsistent Raft log positions");
      }

      boolean measured = flag();
      long ready = number();
      long waiting = number();
      long change = number();
      boolean timed = flag();
      long oldest = number();
      end();
      var sample =
          new SnapshotPlan.LogUsage(
              Response.position(baseTerm, base),
              applied,
              Response.position(tipTerm, tip),
              new SnapshotPlan.Size(
                  applied - base, measured ? OptionalLong.of(ready) : OptionalLong.empty()),
              new SnapshotPlan.Size(
                  tip - applied, measured ? OptionalLong.of(waiting) : OptionalLong.empty()),
              change == 0 ? OptionalLong.empty() : OptionalLong.of(change),
              timed ? OptionalLong.of(oldest) : OptionalLong.empty());

      // A future unsigned tick can exceed Java's signed millisecond clock.
      return new SnapshotPlan(
          alarm < 0 ? SnapshotPlan.Action.CLOCK_LIMIT : trigger,
          sample,
          alarm > 0 ? OptionalLong.of(alarm) : OptionalLong.empty());
    }

    private <T> T choice(T[] values) {
      int index = tag();
      if (index < 0 || index >= values.length) {
        throw new IllegalStateException("Unknown Raft install tag");
      }
      return values[index];
    }

    private SnapshotTransfers transfers() {
      return new SnapshotTransfers(
          number(),
          number(),
          number(),
          number(),
          number(),
          number(),
          number(),
          number(),
          number(),
          flag(),
          Response.position(number(), number()));
    }

    // Bridge::WriteInstalls copies the native steps. Only the host knows
    // which updates have finished on this open. Carry those counts forward.
    private Installations installs(Installations prior) {
      long offers = number();
      long bytes = number();
      long refused = number();
      long covered = number();
      long validated = number();
      long published = number();
      long ready = number();
      var latest = Response.position(number(), number());
      var outcome = choice(Installations.Outcome.values());
      var publication = choice(Installations.Publication.values());
      var suffix = choice(Installations.Suffix.values());
      var through = choice(Installations.Step.values());
      var cut = Response.position(number(), number());
      long first = number();
      var edit =
          new Installations.Edit(
              publication,
              suffix,
              through,
              cut,
              first == 0 ? OptionalLong.empty() : OptionalLong.of(first));
      return new Installations(
          offers,
          bytes,
          refused,
          covered,
          validated,
          published,
          ready,
          prior.activated(),
          prior.reopened(),
          latest,
          outcome,
          edit);
    }

    // Match the outcome values in quorumkit/raft/peer.h. A zero cut
    // means that selection never returned an application position.
    private SnapshotSave save() {
      var result =
          switch (tag()) {
            case 1 -> SnapshotSave.Result.COMPLETE;
            case 2 -> SnapshotSave.Result.NO_READER;
            case 3 -> SnapshotSave.Result.TOO_LARGE;
            case 4 -> SnapshotSave.Result.REFUSED;
            case 5 -> SnapshotSave.Result.SELECTION_FAILED;
            case 6 -> SnapshotSave.Result.ENCODING_FAILED;
            case 7 -> SnapshotSave.Result.UNCHANGED;
            case 8 -> SnapshotSave.Result.UNCERTAIN;
            case 9 -> SnapshotSave.Result.PUBLISHED_INCOMPLETE;
            default -> throw new IllegalStateException("Unknown snapshot save outcome");
          };
      return new SnapshotSave(
          result,
          action(tag()),
          Response.position(number(), number()),
          number(),
          number(),
          number(),
          Duration.ofNanos(number()),
          Duration.ofNanos(number()),
          Duration.ofNanos(number()));
    }

    RequestKind kind() {
      return switch (tag()) {
        case 0 -> RequestKind.PRE_VOTE;
        case 1 -> RequestKind.VOTE;
        case 2 -> RequestKind.APPEND;
        case 3 -> RequestKind.SNAPSHOT;
        case 4 -> RequestKind.TRANSFER;
        default -> throw new IllegalStateException("Unknown Raft request kind");
      };
    }

    private void require(int size) {
      if (size > input.remaining()) {
        throw new IllegalStateException(
            "Truncated Raft field: " + size + " bytes, available " + input.remaining());
      }
    }

    // An install prefix and an image can precede a normal result. Leave
    // the first byte in place when the next reader owns it.
    private boolean take(int expected) {
      require(1);
      if (input.get(input.position()) != expected) {
        return false;
      }
      input.position(input.position() + 1);
      return true;
    }

    int tag() {
      require(1);
      return input.get();
    }

    boolean flag() {
      return switch (tag()) {
        case 0 -> false;
        case 1 -> true;
        default -> throw new IllegalStateException("Invalid Raft flag");
      };
    }

    int update() {
      int kind = tag();
      if (kind < 0 || kind > 2) {
        throw new IllegalStateException("Unknown Raft update");
      }
      return kind;
    }

    private int count(int limit) {
      require(Integer.BYTES);
      int size = input.getInt();
      if (size < 0 || size > limit) {
        throw new IllegalStateException("Raft field count: " + size + ", limit " + limit);
      }
      return size;
    }

    int requests() {
      // Each request has a ticket, a kind and two four-byte lengths. Divide before
      // comparing so a corrupt count cannot wrap the minimum size of the batch.
      return count(Math.max(0, input.remaining() - Integer.BYTES) / 17);
    }

    void end() {
      if (input.hasRemaining()) {
        throw new IllegalStateException("Trailing bytes in Raft reply");
      }
    }

    long number() {
      require(Long.BYTES);
      return input.getLong();
    }

    byte[] snapshot() {
      // A restore or seed check owns the rest of this reply. Reject
      // trailing bytes before passing the image to application code.
      var value = bytes(MAX_SNAPSHOT_BYTES);
      end();
      return value;
    }

    byte[] bytes() {
      return bytes(MAX_PACKET_BYTES);
    }

    byte[] bytes(int limit) {
      int size = count(limit);
      // Check both the profile and this particular frame before allocating.
      require(size);
      byte[] value = new byte[size];
      input.get(value);
      return value;
    }

    String text() {
      return new String(bytes(), UTF_8);
    }

    private List<String> peers() {
      List<String> peers = new ArrayList<>();
      for (int left = count(512); left > 0; left--) {
        peers.add(Raft.id(new String(bytes(256), UTF_8)));
      }

      return List.copyOf(peers);
    }
  }
}
