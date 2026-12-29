# Does the other end speak braft?

The north office plans to replace one braft voter over the weekend.
By Saturday the new program must be able to read Friday's files. If
Monday brings a rollback, the old program must be able to read Sunday's
files too.

[Choose an adapter](braft/docs/index.md) for the packets, storage and
C++ calls you use. [Rehearse both directions](braft/docs/handoff.md)
on a copy. For a new protocol, start with the
[native driver](../website/docs/reference/library.md).
