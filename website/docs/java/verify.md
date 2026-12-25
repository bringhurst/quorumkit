---
sidebar_label: Check three signatures
---

# Can Ada check the winner at home?

A, B and D signed the Moon drawing. The shop has four voters and one
might lie. Ada saved the receipt on her phone. She also has the shop's
list of voter keys from the day she entered.

What happens if someone puts the Mars label on the receipt? Both shops
use the same four voters. Try checking the receipt against each drawing.

[MoonVotes][shop] has the test keys and a copy of the [receipt from Go][go].
In a shop, take the group, configuration, voter keys and slot from a
trusted record. A cashier who gets to pick the keys can pick every signer.

Save this as `java/Check.java`:

```java
import org.quorumkit.bpcon.Certificate;
import org.quorumkit.bpcon.Drawing;
import org.quorumkit.bpcon.VerificationException;
import org.quorumkit.bpcon.Verifier;
import org.quorumkit.machine.Codec;
import org.quorumkit.shop.MoonVotes;

void main() {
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
}
```

Install OpenSSL 3 or later with its development headers. Run from `java/`
with JDK 25. The second class path entry holds `MoonVotes`.

```sh
./gradlew build -Pbpcon=true
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar:build/classes/java/test Check.java
```

```text
Ballot 258: Steve\0
Mars: WRONG_STATEMENT
```

Why print the last zero? All six bytes went into each signature. The
[native verifier](../protocols/bpcon.md#check-a-receipt-offline) checks
all the votes before Java decodes the name. Java encodes it again to
catch a codec that drops the zero. That would give `INVALID_VALUE`.
Use a deterministic codec and an immutable value.

`Certificate` copies up to 7,539 bytes. You can reuse the input buffer
right away. Only a successful check gives you a `VerifiedDecision<String>`.
Keep its `drawing()` with the name. Checking it again needs no network,
clock or disk. A build without the verifier reports `UNAVAILABLE`.

What did Ada pay? These signatures establish the winning name. For the
amount she paid, ask the till for [the sale receipt](lost-receipt.md).

[shop]: https://github.com/bringhurst/quorumkit/blob/master/java/examples/org/quorumkit/shop/MoonVotes.java
[go]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/fixture.h
