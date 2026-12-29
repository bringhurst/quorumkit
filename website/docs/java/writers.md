---
sidebar_label: 'Java: Race two writers'
description: Race two Java writers, restart both and ask a third door for the name.
---

# Can both registrars get a receipt?

The Registry has issued a second paintbrush. Alice and Bob both have
authority to change the name of the next goose due for inspection.
All three boards start with *Gale*.

Alice picks Steve. Bob picks Shirley. They start before either has heard
from the other. Can both changes go through? What will Carol read at C?

[Build the Java library](./first-order.md#open-for-business) and save
this as `Writers.java` in `api/java/`.

```java
import java.io.IOException;
import org.quorumkit.abd.Abd;
import org.quorumkit.machine.Codec;

void main() throws IOException {
  var group = Abd.multiWriter("shared-inspection", 3);

  try (var boards = group.simulate("Gale", Codec.utf8())) {
    // Queue both queries before a packet can reach another door.
    var alice = boards.beginWrite(0, "Steve");
    var bob = boards.beginWrite(1, "Shirley");
    boards.drain();

    IO.println("Alice: " + boards.receipt(alice).orElseThrow().tag());
    IO.println("Bob: " + boards.receipt(bob).orElseThrow().tag());

    // Both calls finished. Only the disks can tell the restarted peers which tag won.
    boards.crash(0);
    boards.crash(1);
    boards.restart(1);
    boards.restart(0);
    IO.println("Carol: " + boards.read(2));
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Writers.java
```

```text
Alice: Tag[counter=1, writer=0]
Bob: Tag[counter=1, writer=1]
Carol: Shirley
```

## Who gets the next number?

Each registrar asks a majority for the highest counter. Both see zero
in this run. Each reserves one on a separate disk. The writer number
breaks the tie. A receipt tells Alice her write took effect. Bob can
replace the name before Alice even gets her receipt.

Try calling `boards.drain()` just after Alice starts. Bob now sees a counter
of at least one. He has to pick two. Every new number must also exceed
the last number that writer saved before the crash.

Give each writer one identity and one disk. Two live copies of A could
spend the same number on different names. Keep the writer policy fixed
for the life of the register. To run [the single-writer example](./sign.md),
use a separate group.

What if Alice has permission to replace Gale alone? If she reads Gale
and then writes Steve, Bob can slip Shirley in between. Put the check
and the update in [one transaction](./cover.md).
