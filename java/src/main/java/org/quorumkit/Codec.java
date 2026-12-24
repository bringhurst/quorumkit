package org.quorumkit;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Objects;
import java.util.function.Function;
import org.jspecify.annotations.NullMarked;

/// The byte format of a command or snapshot. Use the same format on every peer.
@NullMarked
public interface Codec<T> {
  byte[] encode(T value);

  T decode(byte[] bytes);

  /// Reuse a wire format for a domain type. Read a name with its constructor and write it through
  /// its accessor.
  ///
  /// ```
  /// record Rename(String name) {}
  /// var orders = Codec.utf8().map(Rename::new, Rename::name);
  /// ```
  default <U> Codec<U> map(Function<T, U> read, Function<U, T> write) {
    Objects.requireNonNull(read);
    Objects.requireNonNull(write);

    return of(value -> encode(write.apply(value)), bytes -> read.apply(decode(bytes)));
  }

  static <T> Codec<T> of(Function<T, byte[]> encode, Function<byte[], T> decode) {
    Objects.requireNonNull(encode);
    Objects.requireNonNull(decode);

    return new Codec<>() {
      @Override
      public byte[] encode(T value) {
        return Objects.requireNonNull(encode.apply(value));
      }

      @Override
      public T decode(byte[] bytes) {
        return Objects.requireNonNull(decode.apply(bytes));
      }
    };
  }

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
