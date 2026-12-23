---
sidebar_label: Peer IDs and IPv6
---

# Two addresses. How many votes?

```text
peer:   192.0.2.1:8100:7
routes: 192.0.2.1:8100
        [2001:db8::1]:8100
```

One. Every route must reach that **same** replica.

Keep the full ID byte-for-byte in votes, storage, voter lists, and
messages. Both `host:port:index` and `host:port:index:0` parse. Don't
mix spellings for one voter. `ParseReplicaId` checks port, index, and
role without resolving the host. A valid string is still just a claim.
[Authorize it](./live.md).

`LiveRuntime::Options::resolve_peer` maps group and ID to addresses. Read
from a local table without blocking the worker. The runtime folds duplicate
numeric endpoints and picks an address per request. An empty list means
no route. Without a resolver it dials the embedded endpoint, as stock
peers may still do.

## The snapshot has its own address

An offer names one FileService. Set `DriverOptions::snapshot_address` if
the reader lives somewhere other than the endpoint in the local ID.
The receiver checks numeric address and port against the sender's routes,
or its embedded endpoint without a resolver. For a separate file routing
table, set `DriverOptions::authorize_snapshot_source`. Routes never grant
permission to impersonate a peer.

## Migrate from IPv4 to IPv6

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
The voter list can sleep through the whole exercise.
