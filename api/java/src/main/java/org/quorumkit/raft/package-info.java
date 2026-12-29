/// Replicate immutable state with the QuorumKit driver.
///
/// Start with the [application state machine][org.quorumkit.machine]. Each peer runs it on the
/// replica's event thread. Calling a blocking operation on that replica from a transition,
/// including `close`, throws [IllegalStateException].
///
/// ## Where does the command go?
///
/// [Raft] describes one peer. [Raft#open] starts its [Replica]. A [Transport] connects peers.
/// [Simulation] runs those same replicas with a clock you can advance and links you can cut.
///
/// [Replica] and [Leadership] share the same [Operations]. A replica checks its term on each call.
/// A leadership handle stays in the term that issued it. Use [Status] to inspect local progress.
/// Try a proposed voter list with [Voters] to see which outages would leave a quorum.
///
/// ## Which read do I need?
///
/// - [Operations#readWithQuorum()] confirms leadership with a quorum for a linearizable read.
/// - [Leadership#readMembership] confirms the applied voters. Save the view with a planned change.
/// - [Replica#readLocal()] returns the last state this peer published. It can be stale.
/// - [Replica#readAtLeast] waits for the [CommitPosition] in an [Applied] receipt. The state can
///   include later edits too.
///
/// [RejectedException] means the command never entered the log. [NotLeaderException] tells you to
/// look up the leader again. [RequestTimeoutException] ends a read, a wait or a request that hasn't
/// started. After [OutcomeUnknownException], the write may already have committed.
@NullMarked
@DefaultQualifier(value = NonNull.class, locations = TypeUseLocation.UPPER_BOUND)
package org.quorumkit.raft;

import org.checkerframework.checker.nullness.qual.NonNull;
import org.checkerframework.framework.qual.DefaultQualifier;
import org.checkerframework.framework.qual.TypeUseLocation;
import org.jspecify.annotations.NullMarked;
