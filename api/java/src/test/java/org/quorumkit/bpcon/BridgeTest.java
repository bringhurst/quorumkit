package org.quorumkit.bpcon;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertThrows;

import java.nio.ByteBuffer;
import java.util.Arrays;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.condition.EnabledIfSystemProperty;
import org.quorumkit.internal.NativeHandle;
import org.quorumkit.registry.CaptionVotes;

@NullMarked
@EnabledIfSystemProperty(named = "quorumkit.bpcon", matches = "true")
class BridgeTest {
  // Can a short request turn into a promise? Cut the host frame at each byte. The bridge must
  // reject the request before giving Java anything to sign.
  @Test
  void theBridgeNeedsTheWholeBallot() {
    var header = CaptionVotes.drawing().header();
    var create = ByteBuffer.allocate(2 + header.length).put((byte) 0).put(header).put((byte) 3);
    var image = NativeHandle.voterAction(create.flip(), 1 + Identity.MAX_IMAGE_BYTES);
    assertEquals(0, image.get());
    assertEquals(3, image.get(image.position()));

    var frame =
        ByteBuffer.allocate(2 + header.length + Integer.BYTES + image.remaining() + Long.BYTES);
    frame.put((byte) 2).put(header).put((byte) 3);
    frame.putInt(image.remaining()).put(image).putLong(258);
    var request = frame.array();
    int capacity = 1 + Integer.BYTES + Identity.MAX_IMAGE_BYTES + Report.MAX_TEXT_BYTES;
    for (int size = 1; size < request.length; size++) {
      var shortFrame = ByteBuffer.wrap(request, 0, size);
      assertThrows(
          IllegalStateException.class, () -> NativeHandle.voterAction(shortFrame, capacity));
    }

    var extra = ByteBuffer.wrap(Arrays.copyOf(request, request.length + 1));
    assertThrows(IllegalStateException.class, () -> NativeHandle.voterAction(extra, capacity));
    frame.flip();
    assertThrows(IllegalStateException.class, () -> NativeHandle.voterAction(frame, 1));
    var reply = NativeHandle.voterAction(frame, capacity);
    assertEquals(0, reply.get());
    int saved = reply.getInt();
    assertEquals(3, reply.get(reply.position()));
    reply.position(reply.position() + saved);
    assertEquals(3, reply.get(reply.position() + 24));
    assertEquals(3, reply.get(reply.limit() - 1));
  }
}
