---
sidebar_label: 'Java: Check a receipt'
description: Verify a BPCon decision in Java and ask two desks for another copy under one deadline.
---

# Can Alice check the winner at home?

Alice has a receipt for the [cover caption](../bpcon/index.md) on her
phone. A, B and D signed it. Those three desks and C choose a caption for a
postcard. What happens if Mallory sends Alice the very same receipt?

[CaptionVotes][example] has the public test roster and a copy of the
[receipt from Go][go]. Alice pinned the group, configuration, voter keys
and slot when she entered. Anyone who gets to pick the keys after the
vote can pick every signer.

Check the receipt against both drawings. Then ask two desks for another
copy. One reply has a damaged signature. Must Alice wait for both?

Save this as `api/java/Check.java`:

```java
import java.time.Duration;
import java.util.List;
import org.quorumkit.bpcon.Certificate;
import org.quorumkit.bpcon.Client;
import org.quorumkit.bpcon.Drawing;
import org.quorumkit.bpcon.VerificationException;
import org.quorumkit.bpcon.Verifier;
import org.quorumkit.machine.Codec;
import org.quorumkit.registry.CaptionVotes;

void main() throws Exception {
  var drawing = CaptionVotes.drawing();
  var receipt = new Certificate(CaptionVotes.receipt());
  var verifier = new Verifier<>(Codec.utf8());

  var decision = verifier.verify(drawing, receipt);
  var winner = decision.value();
  IO.println("Ballot " + decision.round() + ": " + winner.replace("\0", "\\0"));

  var card = new Drawing("card", drawing.configuration(), drawing.voters(), drawing.slot());
  try {
    verifier.verify(card, receipt);
    throw new AssertionError("The postcard accepted a cover receipt");
  } catch (VerificationException failure) {
    IO.println("Postcard: " + failure.reason());
  }

  // Damage just the last signature on the first route.
  Client.Cashier first =
      (requested, time) -> {
        var copy = CaptionVotes.receipt();
        copy[copy.length - 1] ^= 1;
        return new Certificate(copy);
      };
  Client.Cashier second = (requested, time) -> new Certificate(CaptionVotes.receipt());
  var client = new Client<>(verifier, List.of(first, second));
  var another = client.lookup(drawing, Duration.ofSeconds(5));
  IO.println("Same winner: " + winner.equals(another.value()));
}
```

Install OpenSSL 3.5 or later with its development headers. Run from `api/java/`
with JDK 25. The examples JAR contains `CaptionVotes`, the public test
roster and the receipt.

```sh
./gradlew build -Pbpcon=true
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar:build/libs/quorumkit-examples.jar Check.java
```

```text
Ballot 258: Steve\0
Postcard: WRONG_STATEMENT
Same winner: true
```

Why print the last zero? All six bytes went into each signature. The
[native verifier](../bpcon/receipt.md#check-a-receipt-offline) checks
all the votes before Java decodes the name. Java encodes it again to
catch a codec that drops the zero. That would give `INVALID_VALUE`.
Use a deterministic codec and an immutable value.

`Certificate` copies up to 221,363 bytes. You can reuse the input buffer
right away. Only a successful check gives you a `VerifiedDecision<String>`.
Keep its `drawing()` with the name. Checking it again needs no network,
clock or disk. A build without the verifier reports `UNAVAILABLE`.

## Who has a good copy?

`Client.Cashier` names one route to a desk. `lookup` tries each route
once on a separate virtual thread. One desk can forward all three signed votes. Alice checks each reply with
her offline verifier. One passing receipt settles the question. The
client interrupts the remaining calls and leaves the routes open.

The two desks above read copies in memory. [Try a socket][online]
with one silent desk. A route must honor interruption, use the time
left on Alice's deadline and limit the reply to `Certificate.MAX_BYTES`.
Give the codec time to finish too. Try `Duration.ZERO` to see the call
time out before either route starts.

What if both copies are bad? `NoDecisionException` counts unreachable
desks and rejected replies by reason. A timeout or a missing receipt
leaves Alice free to ask again about the same drawing. Looking up a
receipt starts no ballot.

A signed caption settles the drawing. A fee for a certified copy needs
[its own receipt](lost-receipt.md).

## When can A sign?

[Open four notebooks](./notebook.md) and make Alice's receipt. Then follow
[the four Java voters][voters] through ballot 258. A, C and D
promise to skip earlier ballots. Their `Report` pages show no votes.
A, B and C approve Steve. D checks both signatures on each `Approval`
and casts a `Vote` for Steve. Pack the votes from A, B and D with
`Certificate.pack`. Do all 10,440 bytes have to match Alice's copy from Go?

ML-DSA can use fresh randomness each time it signs. Check both receipts
with `Verifier.verify`. Compare the drawing, ballot and exact name.

`Voter.create` borrows one [identity][identity] and a function that
checks proposals against authenticated applications. Give each
voter one owner thread. Run `prepare`, `approve` and `cast` on it.
A `RefusalException` leaves the disk alone. Try presenting the three
approvals in reverse order. Which check fails?

The native call gives A a new image and the text to sign. A waits for
`save` to return before calling `sign`. Both run in Java. Sign that text
with Ed25519 and ML-DSA-65. Return the two signatures in that order.
After an error, close the voter. If you have the latest complete disk,
use `Voter.reopen` and try a higher ballot. Keep A offline if the disk
might have rolled back. [Why does the last write matter?](../bpcon/receipt.md#what-if-the-power-fails-inside-save)

[identity]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/bpcon/Identity.java
[voters]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/bpcon/VoterTest.java
[online]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/bpcon/ClientTest.java
[example]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/registry/CaptionVotes.java
[go]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/fixture.go
