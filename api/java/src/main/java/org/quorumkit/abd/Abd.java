package org.quorumkit.abd;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.io.IOException;
import java.util.OptionalInt;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.machine.Codec;
import org.quorumkit.transport.Transport;

/// Who can paint the sign? Choose [#singleWriter] for one registrar or [#multiWriter] to let any
/// registrar write. Each peer can read the sign and help copy the answer to a majority.
///
/// @param group unique register name
/// @param size number of peers, from 1 through 64
/// @param writer designated writer or empty if all peers can write
/// @param encoding agreed name of the value format
@NullMarked
public record Abd(String group, int size, OptionalInt writer, String encoding) {
  /// Check the fixed membership and names.
  ///
  /// @param group unique name for this register
  /// @param size number of peers
  /// @param writer designated writer or empty if all peers can write
  /// @param encoding agreed value format
  public Abd {
    checkName(group);
    checkName(encoding);

    int peer = writer.orElse(0);
    if (size < 1 || size > 64 || peer < 0 || peer >= size) {
      throw new IllegalArgumentException(
          "Choose a group of 1 to 64 peers and a writer in the group");
    }
  }

  /// Give a single-writer group a named value format.
  ///
  /// @param group unique name for this register
  /// @param size number of peers
  /// @param writer designated writer, numbered from zero
  /// @param encoding agreed value format
  public Abd(String group, int size, int writer, String encoding) {
    this(group, size, OptionalInt.of(writer), encoding);
  }

  private static void checkName(String name) {
    if (name.isBlank()
        || !UTF_8.newEncoder().canEncode(name)
        || name.getBytes(UTF_8).length > 255) {
      throw new IllegalArgumentException(
          "Give the register and format UTF-8 names up to 255 bytes");
    }
  }

  /// Use the default format name `bytes`. All peers must use the same codec.
  ///
  /// @param group unique name for this register
  /// @param size number of peers
  /// @param writer designated writer, numbered from zero
  /// @return a fixed single-writer group
  public static Abd singleWriter(String group, int size, int writer) {
    return new Abd(group, size, writer, "bytes");
  }

  /// Let every peer write. Each writer asks a majority for the highest counter before reserving its
  /// own. Two writers can pick the same number. The higher peer number breaks that tie.
  ///
  /// @param group unique name for this register
  /// @param size number of peers
  /// @return a fixed group using the default format name `bytes`
  public static Abd multiWriter(String group, int size) {
    return new Abd(group, size, OptionalInt.empty(), "bytes");
  }

  /// Run all peers on this thread with a fixed schedule seed of zero. Pass a seed to
  /// [Simulation#Simulation] to vary the packet delays.
  ///
  /// @param <T> type of the stored value
  /// @param initial name before the first write
  /// @param codec agreed encoding of names
  /// @return a simulation with one fresh disk per peer
  /// @throws IOException if the initial images cannot be saved
  public <T> Simulation<T> simulate(T initial, Codec<T> codec) throws IOException {
    return new Simulation<>(this, 0, initial, codec);
  }

  /// Start a managed peer with an empty store. The client owns its platform thread and route. The
  /// host owns the store and transport.
  ///
  /// @param <T> type of the stored value
  /// @param peer number of the local door
  /// @param store fresh disk to borrow
  /// @param initial value before the first write
  /// @param codec agreed encoding of values
  /// @param transport authenticated packet delivery
  /// @return a client ready to read and serve neighbors
  /// @throws IOException if the new disk cannot be published
  public <T> Client<T> createClient(
      int peer, Store store, T initial, Codec<T> codec, Transport transport) throws IOException {
    var value = codec.encode(initial).clone();
    var service = Service.start(this, peer, transport, bytes -> create(peer, store, value, bytes));
    return new Client<>(service, codec);
  }

  /// Restart a managed peer with its original disk. A write interrupted by the last stop can still
  /// take effect.
  ///
  /// @param <T> type of the stored value
  /// @param peer number of the local door
  /// @param store original disk to borrow
  /// @param initial original initial value
  /// @param codec agreed encoding of values
  /// @param transport authenticated packet delivery
  /// @return a client ready to read and serve neighbors
  /// @throws IOException if the disk cannot be read
  /// @throws IllegalStateException for a missing, damaged or foreign image
  public <T> Client<T> reopenClient(
      int peer, Store store, T initial, Codec<T> codec, Transport transport) throws IOException {
    var value = codec.encode(initial).clone();
    var service = Service.start(this, peer, transport, bytes -> reopen(peer, store, value, bytes));
    return new Client<>(service, codec);
  }

  /// Create a peer on the calling platform thread. Use a fresh store and a new register name.
  ///
  /// @param <T> type of value on the sign
  /// @param peer peer number, starting at zero
  /// @param store empty disk to borrow
  /// @param initial value before the first write
  /// @param codec agreed format for the value
  /// @return the new peer
  /// @throws IOException if the initial image cannot be published
  public <T> Register<T> create(int peer, Store store, T initial, Codec<T> codec)
      throws IOException {
    return new Register<>(this, peer, store, initial, codec, /* create= */ true);
  }

  /// Reopen one peer from its latest image. A write that lost its reply can still take effect.
  ///
  /// @param <T> type of value on the sign
  /// @param peer peer that owns this image
  /// @param store original disk to borrow
  /// @param initial original initial value
  /// @param codec original value format
  /// @return an idle peer
  /// @throws IOException if the image cannot be read
  /// @throws IllegalStateException for a missing, damaged or foreign image
  public <T> Register<T> reopen(int peer, Store store, T initial, Codec<T> codec)
      throws IOException {
    return new Register<>(this, peer, store, initial, codec, /* create= */ false);
  }
}
