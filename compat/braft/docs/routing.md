---
sidebar_label: Peer IDs and IPv6
---

# Two addresses. How many votes?

Alice has moved the north office voter to its replacement machine.
It answers at the old IPv4 address. The front desk can now reach it
over IPv6 too. Here is the front desk's address book:

```text
peer:   192.0.2.1:8100:7
routes: 192.0.2.1:8100
        [2001:db8::1]:8100
```

One vote. Either route has to reach the **same** replica. If we treated
each address as a voter, one machine could help elect two leaders.

Keep the full ID byte-for-byte in votes, storage, voter lists, and
messages. Even a harmless-looking `:0` matters. Both `host:port:index`
and `host:port:index:0` parse, so pick one spelling and stick to it.
`ParseReplicaId` checks port, index, and role without resolving the
host. A valid string is still just a claim. [Authorize it](./live.md).

Where do the two routes go, then? `LiveRuntime::Options::resolve_peer`
maps the group and ID to addresses. Read
from a local table without blocking the worker. The runtime folds duplicate
numeric endpoints and picks an address per request. An empty list means
no route. Without a resolver it dials the embedded endpoint, as stock
peers may still do.

## The snapshot has its own address

So far the caller has been choosing an address. A snapshot reverses
the conversation: the sender offers a file and asks the receiver to
call back for it. The offer names one FileService.

Set `DriverOptions::snapshot_address` if
the reader lives somewhere other than the endpoint in the local ID.
The receiver checks numeric address and port against the sender's routes,
or its embedded endpoint without a resolver. For a separate file routing
table, set `DriverOptions::authorize_snapshot_source`. Routes never grant
permission to impersonate a peer.

## Migrate from IPv4 to IPv6

Move the listener first, then the outbound calls and finally the
address in each snapshot offer.

1. Keep IDs and IPv4 routes. Add a fixed-port dual-stack listener such as
   `[::]:8100` where the IPv6 wildcard accepts IPv4. Update authorization
   for the new sources.
2. Set `outbound_family` to `OutboundFamily::kIPv4` and advertise IPv4
   snapshots. Incoming IPv6 calls can still get replies.
3. Add IPv6 routes. Once receivers are ready, use `OutboundFamily::kAny`.
   Restart one replica at a time for listener or family changes. Switch
   snapshot offers only when recipients can fetch over IPv6.
4. Set `OutboundFamily::kIPv6` when all required routes work. Keep IPv4
   until no stock peer, client, or reader needs it.

Rollback changes the routes, outbound family, and snapshot addresses.
The voter list stays the same.

[Ask the north office to hand over leadership](./administration.md).
Which reply tells Alice that the front desk has won?
