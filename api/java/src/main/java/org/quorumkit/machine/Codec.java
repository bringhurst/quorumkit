package org.quorumkit.machine;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Objects;
import java.util.function.Function;
import org.jspecify.annotations.NullMarked;

/// The byte format of a command or snapshot. Use the same format on every peer.
///
/// @param <T> Java value represented by the bytes
@NullMarked
public interface Codec<T> {
  /// Convert one value to the bytes a peer can store or send.
  ///
  /// @param value command or state to store
  /// @return the complete encoding of one value
  byte[] encode(T value);

  /// Restore a value from the bytes produced by [#encode].
  ///
  /// @param bytes one complete encoding
  /// @return the corresponding command or state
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
  ///
  /// @param <U> application type that shares this format
  /// @param fromStoredValue build an application value after decoding
  /// @param toStoredValue extract the value to encode
  /// @return a codec for `U` that writes this codec's format
  default <U> Codec<U> map(Function<T, U> fromStoredValue, Function<U, T> toStoredValue) {
    Objects.requireNonNull(fromStoredValue);
    Objects.requireNonNull(toStoredValue);

    return of(
        value -> encode(toStoredValue.apply(value)), bytes -> fromStoredValue.apply(decode(bytes)));
  }

  /// Pair an encoder with its inverse.
  ///
  /// @param <T> type the application reads and writes
  /// @param encoder turn a value into bytes
  /// @param decoder recover the value from those bytes
  /// @return a codec that checks both functions for null results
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

  /// {@return a codec for strings stored as UTF-8 without a length prefix}
  static Codec<String> utf8() {
    return of(
        value -> value.getBytes(StandardCharsets.UTF_8),
        bytes -> new String(bytes, StandardCharsets.UTF_8));
  }

  /// Encode a signed long as eight bytes, most significant first. Decoding any other length throws
  /// [IllegalArgumentException].
  ///
  /// @return a big-endian two's complement codec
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
