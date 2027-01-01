package org.quorumkit.coordination;

import java.io.ByteArrayOutputStream;
import java.util.Arrays;
import java.util.Base64;
import java.util.Objects;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.coordination.Tree.Image;
import org.quorumkit.coordination.Tree.Lease;
import org.quorumkit.coordination.Tree.Result;
import org.quorumkit.coordination.Tree.Value;
import org.quorumkit.machine.Codec;
import tools.jackson.core.JacksonException;
import tools.jackson.core.StreamReadConstraints;
import tools.jackson.core.json.JsonFactory;
import tools.jackson.databind.SerializationFeature;
import tools.jackson.databind.json.JsonMapper;

/// Who owns the printer after restart? Each temporary node needs a live session. Each session needs
/// its last result, including a failed comparison. Check both before the owner can replace the
/// tree.
@NullMarked
final class TreeImage {
  private static final int MAX_BYTES = 64 * 1024 * 1024;
  private static final StreamReadConstraints LIMITS =
      StreamReadConstraints.builder()
          .maxDocumentLength(MAX_BYTES)
          .maxStringLength(MAX_BYTES)
          .maxNameLength(MAX_BYTES)
          .build();
  private static final JsonMapper FORMAT =
      JsonMapper.builder(JsonFactory.builder().streamReadConstraints(LIMITS).build())
          .enable(SerializationFeature.ORDER_MAP_ENTRIES_BY_KEYS)
          .build();

  private TreeImage() {}

  static final Codec<Image> CODEC = Codec.of(TreeImage::encode, TreeImage::decode);

  // Several small commands can build a tree larger than a single
  // image. Stop the writer before growing its output past the limit.
  private static final class Output extends ByteArrayOutputStream {
    private void checkSpace(int length) {
      if (length > MAX_BYTES - count) {
        throw new IllegalArgumentException("Coordination image exceeds 64 MiB");
      }
    }

    @Override
    public synchronized void write(int value) {
      checkSpace(1);
      super.write(value);
    }

    @Override
    public synchronized void write(byte[] data, int offset, int length) {
      checkSpace(length);
      super.write(data, offset, length);
    }
  }

  private static byte[] encode(Image image) {
    check(image);
    var bytes = new Output();
    FORMAT.writeValue(bytes, image);
    return bytes.toByteArray();
  }

  private static Image decode(byte[] bytes) {
    if (bytes.length == 0 || bytes.length > MAX_BYTES) {
      throw new IllegalArgumentException("Invalid coordination image size");
    }
    Image image;
    try {
      image = FORMAT.readValue(bytes, Image.class);
    } catch (JacksonException failure) {
      throw new IllegalArgumentException("Invalid coordination image", failure);
    }

    // Compare every byte. A duplicate key, an omitted field or trailing
    // data can otherwise disappear when the JSON reader builds the maps.
    if (!Arrays.equals(bytes, encode(image))) {
      throw new IllegalArgumentException("Unexpected coordination image encoding");
    }
    return image;
  }

  private static void check(Image image) {
    if (image.revision() < 0 || !Objects.equals(image.nodes().get("/"), Tree.ROOT)) {
      throw new IllegalArgumentException("Invalid tree root or revision");
    }
    image.sessions().forEach((id, lease) -> checkSession(image.revision(), id, lease));
    image.nodes().forEach((path, value) -> checkNode(image, path, value));
  }

  private static void checkSession(long revision, long id, Lease lease) {
    var reply = lease.reply();
    Tree.validate(reply.path());

    // The open and each new mutation consume one tree revision. A
    // duplicate uses the saved reply and consumes none.
    if (id <= 0
        || id > reply.revision()
        || reply.revision() > revision
        || lease.sequence() < 0
        || lease.sequence() > reply.revision() - id
        || reply.value().isPresent()
        || !reply.childPaths().isEmpty()
        || (reply.result() != Result.OK && reply.result() != Result.CONFLICT)) {
      throw new IllegalArgumentException("Invalid saved session result");
    }
    if (lease.sequence() == 0
        && (reply.revision() != id || reply.result() != Result.OK || !reply.path().equals("/"))) {
      throw new IllegalArgumentException("Invalid session opening result");
    }
  }

  private static void checkNode(Image image, String path, Value value) {
    if (path.equals("/")) {
      return;
    }
    Tree.validate(path);
    var version = value.version();
    long created = version.creationRevision();
    if (!version.path().equals(path)
        || created <= 0
        || version.lastModifiedRevision() < created
        || version.lastModifiedRevision() > image.revision()) {
      throw new IllegalArgumentException("Invalid node version");
    }

    // A transaction can create a parent and child at the same revision.
    // An ephemeral node can never be a parent.
    var parent = image.nodes().get(Tree.parent(path));
    if (parent == null || parent.owner() != 0 || parent.version().creationRevision() > created) {
      throw new IllegalArgumentException("Invalid parent in coordination image");
    }
    if (value.owner() != 0) {
      // Only a mutation by the owning session can register this node.
      // Its latest saved result must reach at least that revision.
      var lease = image.sessions().get(value.owner());
      if (value.owner() >= created || lease == null || lease.reply().revision() < created) {
        throw new IllegalArgumentException("Invalid node owner in coordination image");
      }
    }

    var data = Base64.getDecoder().decode(value.data());
    if (!Base64.getEncoder().encodeToString(data).equals(value.data())) {
      throw new IllegalArgumentException("Invalid node encoding");
    }
  }
}
