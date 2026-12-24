package org.quorumkit.raft;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Objects;
import java.util.function.Function;
import org.jspecify.annotations.NullMarked;

/// The byte format of a command or snapshot. Use the same format on every peer.
@NullMarked
public interface Codec<T> {
  /// Convert one value to the bytes a peer can store or send.
  byte[] encode(T value);

  /// Restore a value from the bytes produced by [#encode].
  T decode(byte[] bytes);

  /// Reuse a wire format for a domain type. Read a name with its constructor and write it through
  /// its accessor.
  ///
  /// ```
  /// record Rename(String newName) {}
  ///
  /// // Only the name goes on the wire. Each peer rebuilds the command from it.
  /// var renameCodec = Codec.utf8().map(Rename::new, Rename::newName);
  /// ```
  default <U> Codec<U> map(Function<T, U> fromStoredValue, Function<U, T> toStoredValue) {
    Objects.requireNonNull(fromStoredValue);
    Objects.requireNonNull(toStoredValue);

    return of(
        value -> encode(toStoredValue.apply(value)), bytes -> fromStoredValue.apply(decode(bytes)));
  }

  /// Pair an encoder with its inverse.
  static <T> Codec<T> of(Function<T, byte[]> encoder, Function<byte[], T> decoder) {
    Objects.requireNonNull(encoder);
    Objects.requireNonNull(decoder);

    return new Codec<>() {
      @Override
      public byte[] encode(T value) {
        return Objects.requireNonNull(encoder.apply(value));
      }

      @Override
      public T decode(byte[] bytes) {
        return Objects.requireNonNull(decoder.apply(bytes));
      }
    };
  }

  /// Store a string as UTF-8 bytes.
  static Codec<String> utf8() {
    return of(
        value -> value.getBytes(StandardCharsets.UTF_8),
        bytes -> new String(bytes, StandardCharsets.UTF_8));
  }

  /// Encode a signed long as eight bytes, most significant first.
  static Codec<Long> int64() {
    return of(
        value -> ByteBuffer.allocate(Long.BYTES).putLong(value).array(),
        bytes -> {
          if (bytes.length != Long.BYTES) {
            throw new IllegalArgumentException("Expected eight bytes");
          }

          return ByteBuffer.wrap(bytes).getLong();
        });
  }
}
