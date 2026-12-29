/// Coordinate workers through a replicated tree.
///
/// ## Who runs the tree?
///
/// The host opens [Tree#stateMachine()] on its replicas and calls [Coordination#serve]. A worker
/// calls [Coordination#connect(Coordination.Endpoint)] to open a [Session]. Each session owns its
/// temporary nodes and remembers one unanswered mutation. Call [Session#resume()] to recover its
/// reply. The host calls [Coordination.Service#expireIdleSessions] to reclaim abandoned tickets.
///
/// ## Did the sign change while Alice was drawing?
///
/// A [Node] names a typed path. Reading it gives you a [Versioned] value. Its [Version] tells you
/// when the node was created and when its value last changed. A [Watch] shows the current value and
/// child paths together. Alice can use [Transaction#checkVersion] to approve the portrait only if
/// the sign still has the version she saw when she started drawing.
///
/// For a running total, [Counter#addAndGet] returns the total after your addition.
///
/// ## Who gets the printer?
///
/// [Members] gives each worker a temporary [Registration]. An [Election] awards the first place in
/// that queue to a named worker. A [FencedLock] uses the same queue without worker names. Send the
/// [Registration#fencingToken()] with every job so the printer can reject an old owner.
@NullMarked
@DefaultQualifier(value = NonNull.class, locations = TypeUseLocation.UPPER_BOUND)
package org.quorumkit.coordination;

import org.checkerframework.checker.nullness.qual.NonNull;
import org.checkerframework.framework.qual.DefaultQualifier;
import org.checkerframework.framework.qual.TypeUseLocation;
import org.jspecify.annotations.NullMarked;
