package org.quorumkit.registry;

import java.nio.ByteBuffer;
import java.security.GeneralSecurityException;
import java.security.Signature;
import java.util.ArrayList;
import java.util.HexFormat;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.bpcon.Drawing;
import org.quorumkit.bpcon.VoterKey;

/// Can Alice check a receipt with the keys she pinned before the drawing? Read the roster and the
/// votes from separate files. See tests/c/bpcon/fixture.go for the public test seeds.
@NullMarked
public final class CaptionVotes {
  private CaptionVotes() {}

  /// {@return the drawing for the annual report cover, with both public keys for each voter}
  public static Drawing drawing() {
    var roster = ByteBuffer.wrap(CaptionKeys.roster());
    var voters = new ArrayList<VoterKey>();
    var hex = HexFormat.of();
    while (roster.hasRemaining()) {
      var ed = new byte[32];
      var ml = new byte[1952];
      roster.get(ed).get(ml);
      voters.add(new VoterKey(hex.formatHex(ed), hex.formatHex(ml)));
    }
    return new Drawing("book", 7, voters, 3);
  }

  /// Sign one test statement twice. Anyone can sign with these keys. Use them only in this example.
  ///
  /// @param peer seat number starting at zero
  /// @param text exact bytes to sign
  /// @return Ed25519 and ML-DSA-65 signatures in that order
  /// @throws GeneralSecurityException if either signer fails
  public static byte[] sign(int peer, byte[] text) throws GeneralSecurityException {
    var ed = Signature.getInstance("Ed25519");
    ed.initSign(CaptionKeys.ed25519(peer));
    ed.update(text);
    var first = ed.sign();

    var ml = Signature.getInstance("ML-DSA-65");
    ml.initSign(CaptionKeys.mlDsa65(peer));
    ml.update(text);
    var second = ml.sign();

    return ByteBuffer.allocate(first.length + second.length).put(first).put(second).array();
  }

  /// {@return an untrusted copy of the votes from A, B and D}
  public static byte[] receipt() {
    return CaptionKeys.votes();
  }
}
