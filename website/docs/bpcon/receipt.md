---
sidebar_label: Sign and check a receipt
description: Print a BPCon receipt in C, check it offline and cut the power to a C++ voter as it signs.
---

# Can the shop replace a lost receipt?

The cashier gets three votes in ballot 258. The printer eats the
receipt. B leaves. Can the next cashier print the winning name with
A, C and D? Guess which of those three never voted in ballot 258.

## Vote again in C

Start from the [checkout root](../how-to/build-and-test.md) with the
OpenSSL development package, version 3 or later. [The C voters][cashiers]
play the [Moon drawing](./index.md) with signed reports, approvals and
votes. This time the shop numbers the two ballots 258 and 259.

```sh
cmake -S tests -B build/receipt -DQUORUMKIT_BUILD_BPCON=ON
cmake --build build/receipt --target bpcon_voter
./build/receipt/bpcon_voter
```

```text
Ballot 258: 6 bytes for Steve
Ballot 259: 6 bytes for Steve
```

C promised ballot 259 before the last approvals arrived. The cashier
still got a vote from D, who had approved Shirley. Look at `settle`.
A, B and D give us the exact [Go receipt][fixture], down to the last
signature. Why six bytes? There is a zero after Steve. That last byte
counts too.

For ballot 259 we need C's approval from 258. A and C back Steve.
This time A, C and D vote and the cashier checks a new receipt with
the [offline verifier](#check-a-receipt-offline).

To follow one [voter][voter] through those calls, include
`quorumkit/bpcon.h` and link `QuorumKit::BPConC`:

1. Give each signing identity one writer. Save the result of
   `quorumkit_bpcon_create` once for a new drawing. Use
   `quorumkit_bpcon_reopen` on the latest image to check the owner and
   drawing and read the ballot numbers. A missing disk stops the voter.
2. Ask `quorumkit_bpcon_prepare` for a higher ballot. Collect signed
   reports and check the customer proposal. Pass both to
   `quorumkit_bpcon_approve`. Use prior ballot zero for three blank
   vote columns or cite an earlier ballot with [two witnesses](../protocols/bpcon.md#try-to-clear-shirley).
   The voter checks every signature and the meaning of every page.
   Try sending the Moon pages to Mars.
3. Pass matching approval signatures to `quorumkit_bpcon_cast` in
   increasing voter order. Each voter checks them against the same
   drawing, ballot and name. A higher promise can still stop the vote.

Only `QUORUMKIT_BPCON_READY` gives you a new result. For each promise,
approval and vote, publish the first `save.image.size` bytes of
`save.image.bytes`. Then sign the first `save.size` bytes of `save.text`.
Stop if the save fails. The example keeps the disk in memory and uses
public test seeds. A deployment needs durable storage and private keys.

## How big can a page get?

Hire 64 voters. Give the last one 16 different names to approve in
16 ballots. [Fill each name][full] with 1,024 bytes. Change just the
last byte each time. What will voter 63 do with a seventeenth name?

```sh
cmake --build build/receipt --target bpcon_full
./build/receipt/bpcon_full
```

```text
Voter 63: 19935 bytes on disk, 19934 bytes to sign
```

The voter refuses the new name. Try the first name again. Voter 63
can still approve it and cast a vote once it sees 43 approvals.
Now its [next page](../protocols/bpcon.md#who-signed-the-page) needs
room for 16 approvals and one vote. A permission carries at most one
signed page per voter. A page holds no other signed statements.

[cashiers]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/voter.c
[voter]: https://github.com/bringhurst/quorumkit/blob/master/c/src/bpcon/voter.c
[full]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/full.c

## Check a receipt offline

Ada goes home with a copy of the Moon receipt. She knows the name of
the shop, the configuration number, the list of voter keys and the slot
she entered. Can she check the result with the network unplugged?

Run [the C example][verify] from the checkout root:

```sh
cmake -S tests -B build/receipt -DQUORUMKIT_BUILD_BPCON=ON
cmake --build build/receipt --target bpcon_c bpcon_sign
./build/receipt/bpcon_c
./build/receipt/bpcon_sign
```

```text
Moon ballot 258: Steve
Two copies of B: rejected
```

The [test receipt][fixture] comes from Go's `crypto/ed25519`. The
winning name includes a final zero. The C example changes each byte in
turn and tries every shorter length. Then it replaces D's signed vote
with another copy of B's. The [second example][sign] signs a receipt
with all 64 voters. Try sending four real approvals to the learner.
The message kind says approval. The verifier returns
`QUORUMKIT_BPCON_WRONG_STATEMENT`.

To use the [installed library](../how-to/build-and-test.md#check-a-signed-decision),
link `QuorumKit::BPConC` and include `quorumkit/bpcon.h`. Pass the
trusted drawing, the untrusted receipt and space for the answer to
[`quorumkit_bpcon_verify`][c]. Use the answer only on
`QUORUMKIT_BPCON_VERIFIED`. The verifier copies the ballot and value
into the answer. You can release the inputs after the call.

A receipt starts with one signer count byte. Next come [the bytes all
voters sign](../protocols/bpcon.md#could-bo-use-the-same-signatures-on-mars).
The final `65 × count` bytes hold pairs in increasing order of voter
number. Each pair carries one voter byte and 64 bytes of Ed25519
signature on the shared bytes followed by that voter byte. A receipt
can use up to 7,539 bytes. It contains no other receipts.

[The verifier][checker] checks the lengths before reading the ballot
or the name. Lean rebuilds the body and checks the quorum. OpenSSL
checks every signature, including any beyond the first quorum. The shop
must enroll valid, distinct keys and protect the signing keys. A signed
decision tells Ada who won. It cannot tell her whether the shop has
already charged her.

## Which bytes can Ada throw away?

Give a [C++ cashier][cpp] a `Drawing` from the shop and a `Certificate`
pointing into a network buffer. When can the network reuse the buffer?

```sh
cmake -S tests -B build/receipt -DQUORUMKIT_BUILD_BPCON=ON
cmake --build build/receipt --target bpcon_cpp
./build/receipt/bpcon_cpp
```

```text
moon slot 3: 6 verified bytes
```

Link `QuorumKit::BPCon` and include `quorumkit/bpcon/verifier.hpp`.
Call `quorumkit::bpcon::Verify(drawing, certificate)`. Once the call
returns, the network can overwrite the buffer. Use `std::get_if` on
the result to look for a `VerifiedDecision`. It owns a copy of the
drawing, ballot and winning name. A `Rejection` tells you which check
failed. [The example][take] clears the key list and fills the network
buffer with zeros. Ada still has all six bytes, including the final zero.

[Try it in Java](../java/verify.md). What happens when the same four
voters work at the Mars shop?

## What if the power fails inside Save?

A is ready to vote. Its disk reports an error. The last write might
already have reached the disk. Should A sign? What will A tell the next
cashier if the new vote survived?

Run [the C++ voters][desk] with the build from the previous example:

```sh
cmake --build build/receipt --target bpcon_desk
./build/receipt/bpcon_desk
```

```text
ABD: 385 bytes match the Go receipt
ACD: Steve after all 12 power cuts
```

Follow `PowerCut`. A promises, approves and votes. Try losing power
before and after each save and before and after each signature. For all
four cuts during the vote, C and D have already voted for Steve. A
reopens its disk and joins them in ballot 259. The new cashier can
clear Steve whether A reports the old vote or an empty vote column.

Include [`quorumkit/bpcon/voter.hpp`][voter-cpp] and link `QuorumKit::BPCon`.
Give `Voter::Create` a drawing, an `Identity` and a function that checks
the name against authenticated orders for that drawing. Try dropping
the last zero from Steve. The blank pages still pass. The order check
returns false and A refuses to approve.

`Identity` ties the disk to one signing key. `Voter` borrows it until
close. The host must prevent a second writer from using the same key
and disk, including in another process. `Save` must wait for stable
storage. Only then can `Sign` run. An exception stops the voter. Use
`Voter::Reopen` only when `Load` can return the latest complete image.
Keep the voter offline if the disk went missing or may have rolled back.

`GetStatus` shows the floor, the last approval and vote ballots and the
number of approval entries. `Pack` puts the votes into one receipt. Try
packing B's vote twice. `Verify` rejects the receipt. Check every receipt
before showing a customer the winner.

What if `Load` returns a complete image from the wrong day?
[Give A yesterday's disk](./replay.md) and see what Ada can prove.

[desk]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/bpcon/voter.cpp
[voter-cpp]: https://github.com/bringhurst/quorumkit/blob/master/cpp/include/quorumkit/bpcon/voter.hpp
[cpp]: https://github.com/bringhurst/quorumkit/blob/master/cpp/include/quorumkit/bpcon/verifier.hpp
[take]: https://github.com/bringhurst/quorumkit/blob/master/tests/cpp/bpcon/verifier.cpp
[c]: https://github.com/bringhurst/quorumkit/blob/master/c/include/quorumkit/bpcon.h
[checker]: https://github.com/bringhurst/quorumkit/blob/master/c/src/bpcon/verify.c
[verify]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/verify.c
[fixture]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/fixture.h
[sign]: https://github.com/bringhurst/quorumkit/blob/master/tests/c/bpcon/sign.c
