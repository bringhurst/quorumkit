---
sidebar_label: 'C and C++: Sign a receipt'
description: Print a BPCon receipt in C, check it offline and cut the power to a C++ voter as it signs.
---

# Can the Registry replace a lost receipt?

The printer has eaten the receipt for the annual report cover. Mallory
has gone home with desk B's keys. Can the Registry print a replacement
with just A, C and D? One of those three never voted in ballot 258.
Pick one before you run the example.

## Vote again in C

Start from the [checkout root](../how-to/build-and-test.md) with the
OpenSSL development package, version 3.5 or later. [The C voters][desks]
choose a [cover caption](./index.md) with signed reports, approvals and
votes. This run uses ballots 258 and 259.

```sh
cmake -S tests -B build/receipt -DQUORUMKIT_BUILD_BPCON=ON
cmake --build build/receipt --target bpcon_voter
./build/receipt/bpcon_voter
```

```text
Ballot 258: 6 bytes for Steve
Ballot 259: 6 bytes for Steve
```

C promised ballot 259 before the last approvals arrived. The coordinator
still got a vote from D, who had approved Shirley. Look at `settle`.
A, B and D give us the exact [Go receipt][fixture], down to the last
signature. Why six bytes? There is a zero after Steve. That last byte
counts too.

For ballot 259 we need C's approval from 258. A and C back Steve.
This time A, C and D vote and the coordinator checks a new receipt with
the [offline verifier](#check-a-receipt-offline).

To follow one [voter][voter] through those calls, include
`quorumkit/bpcon.h` and link `QuorumKit::BPConC`:

1. Give each signing identity one writer. Save the result of
   `quorumkit_bpcon_v2_create` once for a new drawing. Use
   `quorumkit_bpcon_v2_reopen` on the latest image to check the owner and
   drawing and read the ballot numbers. A missing disk stops the voter.
2. Ask `quorumkit_bpcon_v2_prepare` for a higher ballot. Collect signed
   reports and check the submitted caption. Pass both to
   `quorumkit_bpcon_v2_approve`. Use prior ballot zero for three blank
   vote columns or cite an earlier ballot with [two witnesses](../protocols/bpcon.md#try-to-clear-shirley).
   The voter checks every signature and the meaning of every page.
   Try using the cover reports to pick a postcard caption.
3. Pass matching approval signatures to `quorumkit_bpcon_v2_cast` in
   increasing voter order. Each voter checks them against the same
   drawing, ballot and name. A higher promise can still stop the vote.

Only `QUORUMKIT_BPCON_READY` gives you a new result. For each promise,
approval and vote, publish the first `save.image.size` bytes of
`save.image.bytes`. Sign the first `save.size` bytes of `save.text` with
both keys. Stop if the save or either signing call fails. The example
keeps the disk in memory and uses public test seeds. A deployment needs
durable storage and private keys.

Start a fresh drawing with new keys. Never give a voter an empty disk
to resume an old drawing. Its earlier votes may already have decided
the winner.

## How big can a page get?

Hire 64 voters. Give the last one 16 different names to approve in
16 ballots. [Fill each name][full] with 1,024 bytes. Change just the
last byte each time. What will voter 63 do with a seventeenth name?

```sh
cmake --build build/receipt --target bpcon_full
./build/receipt/bpcon_full
```

```text
Voter 63: 21983 bytes on disk, 21982 bytes to sign
```

The voter refuses the new name. Try the first name again. Voter 63
can still approve it and cast a vote once it sees 43 approvals.
Now its [next page](../protocols/bpcon.md#who-signed-the-page) needs
room for 16 approvals and one vote. A permission carries at most one
signed page per voter. A page holds no other signed statements.

[desks]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/voter.c
[voter]: https://github.com/bringhurst/quorumkit/blob/master/api/c/src/bpcon/voter.c
[full]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/full.c

## Check a receipt offline

Alice takes a copy of the receipt home. She knows the group (`book`),
configuration (7), voter keys and slot (3) for the cover drawing. Can she check the result with the network unplugged?

Run [the C example][verify] from the checkout root:

```sh
cmake -S tests -B build/receipt -DQUORUMKIT_BUILD_BPCON=ON
cmake --build build/receipt --target bpcon_c bpcon_sign
./build/receipt/bpcon_c
./build/receipt/bpcon_sign
```

```text
Cover ballot 258: Steve
Two copies of B: rejected
```

The [test generator][fixture] uses Go's `crypto/ed25519` and `crypto/mldsa`.
The C example reads the saved receipt. Run it without installing Go.
The winning name includes a final zero. The example
changes each byte in turn and tries every shorter length. Then it replaces
D's signed vote with another copy of B's. The [second example][sign] signs a receipt
with all 64 voters. Try sending four real approvals to the learner.
The message kind says approval. The verifier returns
`QUORUMKIT_BPCON_WRONG_STATEMENT`.

To use the [installed library](../how-to/build-and-test.md#check-a-signed-decision),
link `QuorumKit::BPConC` and include `quorumkit/bpcon.h`. Pass the
trusted drawing, the untrusted receipt and space for the answer to
[`quorumkit_bpcon_v2_verify`][c]. Use the answer only on
`QUORUMKIT_BPCON_VERIFIED`. The verifier copies the ballot and value
into the answer. You can release the inputs after the call.

A receipt starts with one signer count byte. Next come [the bytes all
voters sign](../protocols/bpcon.md#could-bob-use-those-signatures-on-a-postcard).
The last `3374 × count` bytes hold one record per signer in increasing
order of voter number:

1. The voter number in one byte.
2. The 64-byte Ed25519 signature.
3. The 3,309-byte ML-DSA-65 signature. Use pure ML-DSA with an empty context.

Both signatures cover the shared bytes followed by the voter byte. Try
removing either signature. The [signature check][signatures] requires
both. A receipt can use up to 221,363 bytes. It contains no other receipts.

[The verifier][checker] checks the lengths before reading the ballot
or the name. Lean rebuilds the body and checks the quorum. OpenSSL
checks every signature, including any beyond the first quorum. The Registry
must enroll valid, distinct keys and protect the signing keys. Alice
now knows which caption won. Did the press use it? Ask the printer.

<span id="which-bytes-can-ada-throw-away" />

## Which bytes can Alice throw away?

Give a [C++ verifier][cpp] a `Drawing` from the Registry and a `Certificate`
pointing into a network buffer. When can the network reuse the buffer?

```sh
cmake -S tests -B build/receipt -DQUORUMKIT_BUILD_BPCON=ON
cmake --build build/receipt --target bpcon_cpp
./build/receipt/bpcon_cpp
```

```text
book slot 3: 6 verified bytes
```

Link `QuorumKit::BPCon` and include `quorumkit/bpcon/verifier.hpp`.
Call `quorumkit::bpcon::Verify(drawing, certificate)`. Once the call
returns, the network can overwrite the buffer. Use `std::get_if` on
the result to look for a `VerifiedDecision`. It owns a copy of the
drawing, ballot and winning name. A `Rejection` tells you which check
failed. [The example][take] clears the key list and fills the network
buffer with zeros. Alice still has all six bytes, including the final zero.

[Try it in Java](../java/verify.md). What happens when the same four
desks choose a caption for a postcard?

## What if the power fails inside Save?

A is ready to vote. Its disk reports an error. The last write might
already have reached the disk. Should A sign? What will A tell the next
coordinator if the new vote survived?

Run [the C++ voters][desk] with the build from the previous example:

```sh
cmake --build build/receipt --target bpcon_desk
./build/receipt/bpcon_desk
```

```text
ABD: 10440 bytes match the Go receipt
ACD: Steve after all 12 power cuts
```

Follow `PowerCut`. A promises, approves and votes. Try losing power
before and after each save and before and after each signature. For all
four cuts during the vote, C and D have already voted for Steve. A
reopens its disk and joins them in ballot 259. The new coordinator can
clear Steve whether A reports the old vote or an empty vote column.

Include [`quorumkit/bpcon/voter.hpp`][voter-cpp] and link `QuorumKit::BPCon`.
Give `Voter::Create` a drawing, an `Identity` and a function that checks
the name against authenticated proposals for that drawing. Try dropping
the last zero from Steve. The blank pages still pass. The proposal check
returns false and A refuses to approve.

`Identity` ties the disk to both signing keys. `Voter` borrows it until
close. The host must prevent a second writer from using either key or
the disk, including in another process. `Save` must wait for stable
storage. Only then can `Sign` run. An exception stops the voter. Use
`Voter::Reopen` only when `Load` can return the latest complete image.
Keep the voter offline if the disk went missing or may have rolled back.

`GetStatus` shows the floor, the last approval and vote ballots and the
number of approval entries. `Pack` puts the votes into one receipt. Try
packing B's vote twice. `Verify` rejects the receipt. Check every receipt
before showing an applicant the winner.

What if `Load` returns a complete image from the wrong day?
[Give A yesterday's disk](./replay.md) and see what Alice can prove.

[desk]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/bpcon/voter.cpp
[voter-cpp]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/bpcon/voter.hpp
[cpp]: https://github.com/bringhurst/quorumkit/blob/master/api/cpp/include/quorumkit/bpcon/verifier.hpp
[take]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/bpcon/verifier.cpp
[c]: https://github.com/bringhurst/quorumkit/blob/master/api/c/include/quorumkit/bpcon.h
[checker]: https://github.com/bringhurst/quorumkit/blob/master/api/c/src/bpcon/verify.c
[verify]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/verify.c
[fixture]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/fixture.go
[signatures]: https://github.com/bringhurst/quorumkit/blob/master/api/c/src/bpcon/signatures.c
[sign]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/sign.c
