package org.quorumkit.internal;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static java.nio.charset.StandardCharsets.UTF_8;

import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.invoke.MethodHandle;
import java.nio.ByteBuffer;
import java.util.Optional;
import java.util.concurrent.locks.ReentrantLock;
import org.jspecify.annotations.NullMarked;

/// Who owns the bytes after a downcall? Each handle keeps its last reply until the next call. Copy
/// the bytes before Java can run another event. Keep the handle on its opening thread so the Lean
/// runtime always sees the same worker.
@NullMarked
public final class NativeHandle implements AutoCloseable {
  private static final SymbolLookup SYMBOLS = load();
  private static final MethodHandle CREATE = bind("create", FunctionDescriptor.of(ADDRESS));
  private static final MethodHandle STOP_OWNER =
      bind("raft_stop_owner", FunctionDescriptor.ofVoid(ADDRESS));
  private static final Optional<MethodHandle> EXPORT = backup("export");
  private static final Optional<MethodHandle> SEED = backup("seed");
  private static final Optional<MethodHandle> PIN =
      SYMBOLS
          .find("qk_java_raft_pin")
          .map(symbol ->
              Linker.nativeLinker()
                  .downcallHandle(
                      symbol, FunctionDescriptor.of(JAVA_INT, ADDRESS, ADDRESS, ADDRESS)));
  private static final MethodHandle RAFT_RETIRE =
      bind("raft_retire", FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_LONG));
  private static final MethodHandle RAFT_CAN_LOSE =
      bind(
          "raft_can_lose",
          FunctionDescriptor.of(
              JAVA_INT, ADDRESS, JAVA_INT, ADDRESS, JAVA_INT, ADDRESS, JAVA_INT, JAVA_INT));
  private static final MethodHandle ABD_CREATE = bind("abd_create", FunctionDescriptor.of(ADDRESS));
  private static final MethodHandle PAXOS_CREATE =
      bind("paxos_create", FunctionDescriptor.of(ADDRESS));
  private static final MethodHandle PAXOS_PIN =
      bind("paxos_pin", FunctionDescriptor.of(ADDRESS, ADDRESS, JAVA_LONG));
  private static final MethodHandle FAST_CREATE =
      bind("fast_create", FunctionDescriptor.of(ADDRESS));
  private static final MethodHandle RING_CREATE =
      bind("ring_create", FunctionDescriptor.of(ADDRESS));
  private static final Optional<MethodHandle> VERIFY = bpcon("verify");
  private static final Optional<MethodHandle> VOTER = bpcon("voter");
  private static final MethodHandle CLOSE = bind("close", FunctionDescriptor.ofVoid(ADDRESS));
  private static final MethodHandle CALL =
      bind(
          "call",
          FunctionDescriptor.of(
              JAVA_LONG, ADDRESS, JAVA_INT, JAVA_LONG, ADDRESS, JAVA_LONG, ADDRESS));

  private static SymbolLookup load() {
    System.loadLibrary("quorumkit_java");
    return SymbolLookup.loaderLookup();
  }

  static MethodHandle bind(String name, FunctionDescriptor signature) {
    var symbol = SYMBOLS.find("qk_java_" + name).orElseThrow();
    return Linker.nativeLinker().downcallHandle(symbol, signature);
  }

  private static Optional<MethodHandle> backup(String operation) {
    return SYMBOLS
        .find("qk_java_raft_" + operation)
        .map(
            symbol -> Linker.nativeLinker().downcallHandle(symbol, FunctionDescriptor.of(ADDRESS)));
  }

  private static Optional<MethodHandle> bpcon(String operation) {
    var call = FunctionDescriptor.of(JAVA_INT, ADDRESS, JAVA_LONG, ADDRESS, JAVA_LONG);
    return SYMBOLS
        .find("qk_java_bpcon_v2_" + operation)
        .map(symbol -> Linker.nativeLinker().downcallHandle(symbol, call));
  }

  private final Thread owner = Thread.currentThread();
  private final MemorySegment handle;
  // A voter can observe an export after its worker times out. Publish
  // closure to that thread. The job lease protects the native borrow.
  private volatile boolean closed;

  /// {@return an unopened handle for the Raft bridge}
  public static NativeHandle raft() {
    return new NativeHandle(CREATE);
  }

  /// Release the simulated voter's tickets and buffers. Keep its disk open for restart.
  public void stopOwner() {
    if (!closed) {
      checkOwner();
      try {
        STOP_OWNER.invokeExact(handle);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }
    }
  }

  /// Attach this voter to a shared packet pool.
  ///
  /// @param slots snapshot reservations for one direction
  /// @param incoming true for incoming stages, false for outgoing packets
  public void shareTransfers(TransferSlots slots, boolean incoming) {
    checkOwner();
    slots.attach(handle, incoming);
  }

  /// Take the hold on this turn's snapshot. The transport owns it until completion.
  ///
  /// @param id outgoing call number
  /// @return the action that releases the packet credit
  public Runnable holdTransfer(long id) {
    checkOwner();
    return TransferSlots.hold(handle, id);
  }

  /// Reserve a local snapshot on this voter. Always call releaseCapture in a finally block.
  ///
  /// @param pool shared volume allowance
  /// @param now owner tick in milliseconds
  /// @param request encoded policy, limits and deadlines
  /// @return the checked cut or the reason to wait
  public SnapshotSlots.Offer reserveCapture(SnapshotSlots pool, long now, byte[] request) {
    checkOwner();
    return pool.reserve(handle, now, request);
  }

  /// Return the slot after releasing the encoder buffers. Closing a failed voter already did this.
  public void releaseCapture() {
    if (!closed) {
      checkOwner();
      SnapshotSlots.release(handle);
    }
  }

  /// {@return a private recovery handle with no transport or client routes}
  public static NativeHandle raftSeed() {
    return new NativeHandle(
        SEED.orElseThrow(() -> new UnsupportedOperationException("Build with -Pbackup=true")));
  }

  /// The worker owns one reservation. The voter borrows the job only while it selects an image.
  public static final class Export implements AutoCloseable {
    private final NativeHandle worker;
    private final ReentrantLock lease = new ReentrantLock();

    /// Reserve a private job directory before contacting the voter.
    ///
    /// @param options encoded queue, enrollment, format and limits
    public Export(byte[] options) {
      worker =
          new NativeHandle(
              EXPORT.orElseThrow(
                  () -> new UnsupportedOperationException("Build with -Pbackup=true")));
      try {
        check(worker.call(0, 0, options));
      } catch (RuntimeException | Error failure) {
        worker.close();
        throw failure;
      }
    }

    private static void check(ByteBuffer reply) {
      if (reply.remaining() != 1 || reply.get() != '1') {
        throw new IllegalStateException("Invalid backup response");
      }
    }

    /// Sync the local copy and ready marker on the worker thread.
    public void finish() {
      lease.lock();
      try {
        check(worker.call(1, 0, new byte[0]));
      } finally {
        lease.unlock();
      }
    }

    /// Wait for an outstanding selection before releasing the reservation.
    @Override
    public void close() {
      lease.lock();
      try {
        worker.close();
      } finally {
        lease.unlock();
      }
    }
  }

  /// Position of a checked image in one group.
  ///
  /// @param term term of the last included entry
  /// @param index index of the last included entry
  public record Cut(long term, long index) {}

  /// Select a published Raft image without copying its bytes into Java.
  ///
  /// @param job the worker's open reservation
  /// @return the selected cut, empty if the requested position is still ahead
  public Optional<Cut> pin(Export job) {
    checkOwner();
    // The worker can time out while its request is queued. Never wait
    // behind its file I/O or borrow a handle after the worker closes it.
    if (!job.lease.tryLock()) {
      throw new IllegalArgumentException("The backup worker still owns the job");
    }
    try (var arena = Arena.ofConfined()) {
      if (job.worker.closed) {
        throw new IllegalArgumentException("The backup job has closed");
      }
      var output = arena.allocate(JAVA_LONG, 2);
      int status;
      try {
        status = (int) PIN.orElseThrow().invokeExact(handle, job.worker.handle, output);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }
      return switch (status) {
        case 0 ->
            Optional.of(new Cut(output.getAtIndex(JAVA_LONG, 0), output.getAtIndex(JAVA_LONG, 1)));
        case 1 -> Optional.empty();
        case 2 -> throw new IllegalArgumentException("Check the backup job and source");
        default -> throw new IllegalStateException("Cannot check the published Raft snapshot");
      };
    } finally {
      job.lease.unlock();
    }
  }

  /// Retire a closed voter without opening a driver.
  ///
  /// @param request encoded path, local name and stable membership
  /// @return false if the membership no longer covers the store
  /// @throws IllegalStateException if the native call or a disk operation fails
  public static boolean raftRetire(byte[] request) {
    try (var arena = Arena.ofConfined()) {
      var input = arena.allocateFrom(JAVA_BYTE, request);
      int status;
      try {
        status = (int) RAFT_RETIRE.invokeExact(input, input.byteSize());
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      return switch (status) {
        case 0 -> true;
        case 1 -> false;
        default -> throw new IllegalStateException("Cannot retire the Raft voter directory");
      };
    }
  }

  /// Try a proposed Raft configuration in one call. The caller owns all three arrays.
  ///
  /// @param voters new or stable voter list
  /// @param oldVoters old list during a change, empty for a stable group
  /// @param available peers that can vote
  /// @param losses additional peers to take offline
  /// @return whether every such outage leaves a quorum
  public static boolean raftCanLose(long[] voters, long[] oldVoters, long[] available, int losses) {
    try (var arena = Arena.ofConfined()) {
      var current = arena.allocateFrom(JAVA_LONG, voters);
      var previous = arena.allocateFrom(JAVA_LONG, oldVoters);
      var up = arena.allocateFrom(JAVA_LONG, available);

      try {
        return (int)
                RAFT_CAN_LOSE.invokeExact(
                    current,
                    voters.length,
                    previous,
                    oldVoters.length,
                    up,
                    available.length,
                    losses)
            != 0;
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }
    }
  }

  /// {@return an unopened handle for the ABD bridge}
  public static NativeHandle abd() {
    return new NativeHandle(ABD_CREATE);
  }

  /// {@return an unopened handle for the Paxos bridge}
  public static NativeHandle paxos() {
    return new NativeHandle(PAXOS_CREATE);
  }

  /// Hold the saved checkpoint after the last application callback returns.
  ///
  /// @param cut exact published slot observed by this host
  /// @return a transferable reference without any voting state
  public PinnedBook pinBook(long cut) {
    checkOwner();
    return new PinnedBook(handle, cut);
  }

  /// The immutable image can move to another thread. Protect the reply buffer and close separately
  /// from the voter. Neither operation takes a lock on the journal.
  public static final class PinnedBook implements AutoCloseable {
    private final MemorySegment copy;
    private boolean closed;

    private PinnedBook(MemorySegment owner, long cut) {
      try {
        copy = (MemorySegment) PAXOS_PIN.invokeExact(owner, cut);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }
      if (copy.equals(MemorySegment.NULL)) {
        throw new IllegalStateException("Cannot pin the published Paxos checkpoint");
      }
    }

    /// Encode the selected checkpoint on a worker.
    ///
    /// @param instance unique group lifetime
    /// @param from first slot with saved results
    /// @return private bytes for the archive
    public synchronized byte[] encode(byte[] instance, long from) {
      if (closed) {
        throw new IllegalStateException("Checkpoint copy closed");
      }
      return invoke(copy, 0, from, instance);
    }

    @Override
    public synchronized void close() {
      if (!closed) {
        closed = true;
        release(copy);
      }
    }
  }

  /// {@return an unopened handle for the Fast Paxos bridge}
  public static NativeHandle fast() {
    return new NativeHandle(FAST_CREATE);
  }

  /// {@return an unopened handle for the unicast Ring Paxos bridge}
  public static NativeHandle ring() {
    return new NativeHandle(RING_CREATE);
  }

  /// Verify a BPCon certificate in one call on the calling thread.
  ///
  /// @param request trusted drawing followed by the receipt
  /// @return a rejection code or the ballot and winning bytes
  /// @throws IllegalStateException if the verifier is unavailable
  public static ByteBuffer verifyDrawing(byte[] request) {
    return bpconCall(VERIFY, ByteBuffer.wrap(request), 1 + Long.BYTES + 1024);
  }

  /// Stage one BPCon action. Only Java can publish the image and sign the text.
  ///
  /// @param request encoded action and its evidence
  /// @param capacity maximum reply size for this action, including the result byte
  /// @return a refusal, a save, the voter's status or a packed receipt
  public static ByteBuffer voterAction(ByteBuffer request, int capacity) {
    return bpconCall(VOTER, request, capacity);
  }

  private static ByteBuffer bpconCall(
      Optional<MethodHandle> operation, ByteBuffer request, int capacity) {
    var call = operation.orElseThrow(() -> new IllegalStateException("Build with -Pbpcon=true"));

    try (var arena = Arena.ofConfined()) {
      var input = arena.allocate(request.remaining()).copyFrom(MemorySegment.ofBuffer(request));
      var output = arena.allocate(capacity);
      int size;
      try {
        size = (int) call.invokeExact(input, input.byteSize(), output, output.byteSize());
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      if (size < 1 || size > output.byteSize()) {
        throw new IllegalStateException("BPCon call failed");
      }
      return ByteBuffer.wrap(output.asSlice(0, size).toArray(JAVA_BYTE));
    }
  }

  private NativeHandle(MethodHandle create) {
    if (owner.isVirtual()) {
      throw new IllegalStateException("Run the driver on a platform thread");
    }

    try {
      handle = (MemorySegment) create.invokeExact();
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }

    if (handle.equals(MemorySegment.NULL)) {
      throw new IllegalStateException("Could not allocate a replica");
    }
  }

  private void checkOwner() {
    if (Thread.currentThread() != owner || closed) {
      throw new IllegalStateException("Driver closed or called from another thread");
    }
  }

  /// Free the native handle on the thread that created it.
  @Override
  public void close() {
    checkOwner();
    closed = true;
    release(handle);
  }

  private static void release(MemorySegment handle) {
    try {
      CLOSE.invokeExact(handle);
    } catch (Throwable failure) {
      throw new IllegalStateException(failure);
    }
  }

  /// Send one event. A positive size counts response bytes. A negative size gives the length of a
  /// UTF-8 error message.
  ///
  /// @param operation operation number in the matching native bridge
  /// @param argument scalar field for this operation
  /// @param request encoded fields for this operation
  /// @return a Java copy of the reply in network byte order
  /// @throws IllegalStateException on a native failure or use outside the handle's lifetime or
  ///   thread
  public ByteBuffer call(int operation, long argument, byte[] request) {
    checkOwner();
    return ByteBuffer.wrap(invoke(handle, operation, argument, request));
  }

  // Callers hold either the driver thread or the independent book lock until the last byte is
  // copied.
  private static byte[] invoke(MemorySegment handle, int operation, long argument, byte[] request) {
    try (var arena = Arena.ofConfined()) {
      var input = arena.allocateFrom(JAVA_BYTE, request);
      var output = arena.allocate(ADDRESS);
      long size;

      try {
        size =
            (long) CALL.invokeExact(handle, operation, argument, input, input.byteSize(), output);
      } catch (Throwable failure) {
        throw new IllegalStateException(failure);
      }

      if (size == 0) {
        throw new IllegalStateException("Native driver failed");
      }

      var bytes = output.get(ADDRESS, 0).reinterpret(Math.abs(size)).toArray(JAVA_BYTE);
      if (size < 0) {
        throw new IllegalStateException(new String(bytes, UTF_8));
      }

      return bytes;
    }
  }
}
