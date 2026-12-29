---
sidebar_label: 'Java: Race two writers'
description: Race two Java writers, restart both and ask a third door for the name.
---

# Can both cashiers get a receipt?

Ada paints *Steve* at door A. Bo paints *Shirley* at B. They start
before either has heard from the other. When both have receipts,
what will Charlie read at C?

[Build the Java library](./first-order.md#open-for-business) and save
this as `Writers.java` in `api/java/`.

```java
import java.io.IOException;
import org.quorumkit.abd.Abd;
import org.quorumkit.machine.Codec;

void main() throws IOException {
  var group = Abd.multiWriter("shop-sign", 3);

  try (var shop = group.simulate("Moon", Codec.utf8())) {
    var ada = shop.beginWrite(0, "Steve");
    var bo = shop.beginWrite(1, "Shirley");
    shop.drain();

    IO.println("Ada: " + shop.receipt(ada).orElseThrow().tag());
    IO.println("Bo: " + shop.receipt(bo).orElseThrow().tag());

    shop.crash(0);
    shop.crash(1);
    shop.restart(1);
    shop.restart(0);
    IO.println("Charlie: " + shop.read(2));
  }
}
```

```sh
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
  -cp build/libs/quorumkit-all.jar Writers.java
```

```text
Ada: Tag[counter=1, writer=0]
Bo: Tag[counter=1, writer=1]
Charlie: Shirley
```

## Who gets the next number?

Each cashier asks a majority for the highest counter. Both see zero
in this run. Each reserves one on a separate disk. The writer number
breaks the tie. A receipt tells Ada her write took effect. Bo can
replace the name before Ada even gets her receipt.

Try calling `shop.drain()` just after Ada starts. Bo now sees a counter
of at least one. He has to pick two. Every new number must also exceed
the last number that writer saved before the crash.

Give each writer one identity and one disk. Two live copies of A could
spend the same number on different names. Keep the writer policy fixed
for the life of the register. To run [the single-writer example](./sign.md),
use a separate group.

Need to sell the Moon **only** if it still says *Moon*? Put the test
and the sale in one order at [the till](./two-tills.md). A read followed
by a write leaves time for the other cashier to get there first.
