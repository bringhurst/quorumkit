---
sidebar_label: 'Java: Reopen a voter'
description: Save an approval for Shirley, close the voter and see which name it can vote for after lunch.
---

# Did D change its mind?

The annual report needs a caption. Desk D approves Shirley and closes
for lunch. A, B and C approve Steve.
D comes back to three approvals for Steve and a notebook that says
Shirley. Can D give Alice the vote she needs for [her receipt](./verify.md)?

Give each voter a directory. Close D's notebook after the approval.
Open it again for the vote. Predict which ballot numbers we'll see in
D's approval and vote columns each time we open it.

Save this as `api/java/Notebook.java`:

```java
import static java.nio.charset.StandardCharsets.UTF_8;

import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.List;
import org.quorumkit.bpcon.Certificate;
import org.quorumkit.bpcon.Drawing;
import org.quorumkit.bpcon.FileIdentity;
import org.quorumkit.bpcon.Proposal;
import org.quorumkit.bpcon.Verifier;
import org.quorumkit.bpcon.Voter;
import org.quorumkit.machine.Codec;
import org.quorumkit.registry.CaptionKeys;
import org.quorumkit.registry.CaptionVotes;

final Drawing book = CaptionVotes.drawing();
final Proposal steve = new Proposal(258, "Steve\0".getBytes(UTF_8));
final Proposal shirley = new Proposal(258, "Shirley".getBytes(UTF_8));

boolean submitted(Drawing drawing, Proposal proposal) {
  var name = proposal.value();
  return drawing.equals(book)
      && (Arrays.equals(name, steve.value()) || Arrays.equals(name, shirley.value()));
}

FileIdentity desk(Path home, int seat) throws Exception {
  return new FileIdentity(
      home, book.voters().get(seat), CaptionKeys.ed25519(seat), CaptionKeys.mlDsa65(seat));
}

void readPage(Voter d) {
  var page = d.status();
  IO.println("D approved at " + page.lastApproval() + ", voted at " + page.lastVote());
}

void main(String[] args) throws Exception {
  var home = Files.createDirectory(Path.of(args[0]));
  var fourth = Files.createDirectory(home.resolve("D"));

  try (var first = desk(Files.createDirectory(home.resolve("A")), 0);
      var second = desk(Files.createDirectory(home.resolve("B")), 1);
      var third = desk(Files.createDirectory(home.resolve("C")), 2);
      var a = Voter.create(book, first, this::submitted);
      var b = Voter.create(book, second, this::submitted);
      var c = Voter.create(book, third, this::submitted)) {
    var pages = List.of(a.prepare(258), b.prepare(258), c.prepare(258));
    try (var disk = desk(fourth, 3);
        var d = Voter.create(book, disk, this::submitted)) {
      // Leave just the approval on disk. The vote arrives after lunch.
      d.approve(shirley, 0, pages);
    }

    var approvals =
        List.of(a.approve(steve, 0, pages), b.approve(steve, 0, pages), c.approve(steve, 0, pages));

    try (var disk = desk(fourth, 3);
        var d = Voter.reopen(book, disk, this::submitted)) {
      readPage(d);

      var votes =
          List.of(a.cast(steve, approvals), b.cast(steve, approvals), d.cast(steve, approvals));
      var receipt = Certificate.pack(votes);
      var verifier = new Verifier<>(Codec.utf8());
      var winner = verifier.verify(book, receipt);
      var copy = verifier.verify(book, new Certificate(CaptionVotes.receipt()));

      IO.println(winner.value().replace("\0", "\\0"));
      IO.println("Same winner: " + winner.value().equals(copy.value()));
    }
  }

  try (var disk = desk(fourth, 3);
      var d = Voter.reopen(book, disk, this::submitted)) {
    readPage(d);
  }
}
```

Use JDK 25 and OpenSSL 3.5 or later with its development headers. Run
from `api/java/`. Use a new directory for each run. The examples
JAR includes `CaptionVotes` and its public test keys. Anyone can sign with them.

```sh
./gradlew build -Pbpcon=true
home="$(mktemp -d)/caption"
java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp build/libs/quorumkit-all.jar:build/libs/quorumkit-examples.jar Notebook.java "$home"
```

```text
D approved at 258, voted at 0
Steve\0
Same winner: true
D approved at 258, voted at 258
```

Zero means the column is empty. D spent its one approval on Shirley.
The three approvals from A, B and C let D vote for Steve. Both receipts
name the same winner. D's next report will name Steve
in the vote column and Shirley in the approval column.

Try `d.prepare(259)` just after the first `readPage(d)`. D promises
to sit out ballot 258. The same `cast` call now throws `RefusalException`.
Which name would [the next coordinator](../protocols/bpcon.md#drop-the-last-votes)
see on D's page?

## What belongs in the directory?

Look in `"$home/D"` after the program exits:

- `lock` stays put. Every writer locks this file. Close the voter
  before closing the identity that owns the lock.
- `enrolled` marks the first save. Delete just `image` and try opening
  D. Both `create` and `reopen` fail.
- `image` holds D's latest promise, vote and approvals. `FileIdentity`
  writes a sibling file, syncs it, renames it and syncs the directory.
  Only then can D sign a reply.

Give each voter a private directory on a local disk that supports
these operations. Keep both private keys in the host's key store.
[FileIdentity][identity] signs a separate enrollment message at open.
It checks both signatures against the Ed25519 and ML-DSA-65 public keys
for that seat. Give `submitted` the exact bytes of authenticated proposals for this drawing.

What if a backup restores **all three** files? The lock can keep two
writers apart. It has no way to tell which copy is newest. [Try the old
disk](../bpcon/replay.md#what-would-the-signatures-tell-alice). Leave D offline
if you lose the directory or have any doubt about the latest image.

## Can C++ take D's next shift?

Run `./gradlew test -Pbpcon=true --tests org.quorumkit.bpcon.ExchangeTest`
from `api/java/`. [Java][exchange] closes D after approving Shirley.
[A C++ process][cpp] takes the same lock and reopens D. Try opening
D in Java now. The lock keeps Java out until C++ finishes the vote.

D checks the three approvals from Java. Drop the final zero byte from
`Steve\0` and the signatures fail. Give D all six bytes. D saves its
vote and signs it. Java combines that vote with A's and B's and checks
Alice's receipt.

Leave C offline. In ballot 259, Java reopens D and collects reports
from A, B and D. All three voted for Steve. A and B remember approving
Steve in ballot 258. That gives D [the two witnesses](../protocols/bpcon.md#drop-the-last-votes)
it needs to approve Steve now. D's notebook has two names in the
approval column.

After the experiment, remove the four test directories with `rm -r "$home"`.

[identity]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/main/java/org/quorumkit/bpcon/FileIdentity.java
[exchange]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/java/org/quorumkit/bpcon/ExchangeTest.java
[cpp]: https://github.com/bringhurst/quorumkit/blob/master/api/java/src/test/cpp/bpcon/exchange.cpp
