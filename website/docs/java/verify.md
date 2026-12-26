---
sidebar_label: 'Java: Check a receipt'
description: Verify a BPCon decision in Java and ask two cashiers for another copy under one deadline.
---

# Can Ada check the winner at home?

A, B and D signed the [Moon drawing](../bpcon/index.md). The shop has
four voters and one might lie. Ada saved the receipt on her phone.
She also has the shop's list of voter keys from the day she entered.

What happens if someone puts the Mars label on the receipt? Both shops
use the same four voters. Try checking the receipt against each drawing.

[MoonVotes][shop] has the test keys and a copy of the [receipt from Go][go].
In a shop, take the group, configuration, voter keys and slot from a
trusted record. A cashier who gets to pick the keys can pick every signer.

Now ask two cashiers for another copy. One hands Ada a receipt with
one damaged signature. Which answer should Ada take home?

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
import org.quorumkit.shop.MoonVotes;

void main() throws Exception {
  var drawing = MoonVotes.drawing();
  var evidence = new Certificate(MoonVotes.receipt());
  var verifier = new Verifier<>(Codec.utf8());

  var decision = verifier.verify(drawing, evidence);
  var winner = decision.value();
  IO.println("Ballot " + decision.round() + ": " + winner.replace("\0", "\\0"));

  var mars = new Drawing("mars", drawing.configuration(), drawing.voters(), drawing.slot());
  try {
    verifier.verify(mars, evidence);
    throw new AssertionError("Mars accepted a Moon receipt");
  } catch (VerificationException failure) {
    IO.println("Mars: " + failure.reason());
  }

  Client.Cashier first =
      (shop, time) -> {
        var copy = MoonVotes.receipt();
        copy[copy.length - 1] ^= 1;
        return new Certificate(copy);
      };
  Client.Cashier second = (shop, time) -> new Certificate(MoonVotes.receipt());
  var client = new Client<>(verifier, List.of(first, second));
  var another = client.lookup(drawing, Duration.ofSeconds(5));
  IO.println("Same winner: " + winner.equals(another.value()));
}
```

Install OpenSSL 3.5 or later with its development headers. Run from `api/java/`
with JDK 25. The last two class path entries hold `MoonVotes`, the test
roster and the receipt.

```sh
./gradlew build -Pbpcon=true
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar:build/classes/java/test:build/resources/test Check.java
```

```text
Ballot 258: Steve\0
Mars: WRONG_STATEMENT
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

`lookup` asks each cashier once on a separate virtual thread. One
cashier can forward all three signed votes. Ada checks each reply with
her offline verifier. One passing receipt settles the question. The
client interrupts the remaining calls and leaves the routes open.

The two cashiers above read copies in memory. [Try a socket][online]
with one silent cashier. A route must honor interruption, use the time
left on Ada's deadline and limit the reply to `Certificate.MAX_BYTES`.
Give the codec time to finish too. Try `Duration.ZERO` to see the call
time out before either route starts.

What if both copies are bad? `NoDecisionException` counts unreachable
cashiers and rejected replies by reason. A timeout or a missing receipt
leaves Ada free to ask again about the same drawing. Looking up a
receipt starts no ballot.

What did Ada pay? These signatures establish the winning name. For the
amount she paid, ask the till for [the sale receipt](lost-receipt.md).

## When can A sign?

[Open four notebooks](./notebook.md) and make Ada's receipt. Then follow
[the four Java voters][voters] through ballot 258. A, C and D
promise to skip earlier ballots. Their `Report` pages show no votes.
A, B and C approve Steve. D checks both signatures on each `Approval`
and casts a `Vote` for Steve. Pack the votes from A, B and D with
`Certificate.pack`. Do all 10,440 bytes have to match Ada's copy from Go?

ML-DSA can use fresh randomness each time it signs. Check both receipts
with `Verifier.verify`. Compare the drawing, ballot and exact name.

`Voter.create` borrows one [identity][identity] and a function that
checks proposals against authenticated customer orders. Give each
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
[shop]: https://github.com/bringhurst/quorumkit/blob/master/api/java/examples/org/quorumkit/shop/MoonVotes.java
[go]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/fixture.go
