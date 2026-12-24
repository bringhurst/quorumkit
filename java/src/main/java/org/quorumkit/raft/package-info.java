/// Replicate immutable state with the QuorumKit driver.
///
/// ## What should the customer get back?
///
/// A counter can return its new total with [StateMachine#returningNewState]. If Ada wants the
/// previous name on her receipt, use [StateMachine#returningCustomResult]. A [Transition] pairs the
/// state to keep with the result to hand back. A [Codec] turns commands or snapshots into bytes and
/// back.
///
/// ## Where does the order go?
///
/// [Raft] describes one peer. [Raft#open] starts its [Replica]. A [Transport] connects peers.
/// [Simulation] runs those same replicas with a clock you can advance and links you can cut.
///
/// [Replica] and [Leadership] share the same [Operations]. A replica checks its term on each call.
/// A leadership handle stays in the term that issued it. Use [Status] to inspect local progress.
///
/// ## Which read do I need?
///
/// - [Operations#readWithQuorum()] confirms leadership with a quorum for a linearizable read.
/// - [Replica#readLocal()] returns the last state this peer published. It can be stale.
/// - [Replica#readAtLeast] waits for the [CommitPosition] in an [Applied] receipt. The state can
///   include later orders too.
///
/// [RejectedException] means the order never entered the log. [NotLeaderException] tells you to
/// look up the leader again. [RequestTimeoutException] ends a read, a wait or a request that hasn't
/// started. After [OutcomeUnknownException], the order may already have committed.
@NullMarked
@DefaultQualifier(value = NonNull.class, locations = TypeUseLocation.UPPER_BOUND)
package org.quorumkit.raft;

import org.checkerframework.checker.nullness.qual.NonNull;
import org.checkerframework.framework.qual.DefaultQualifier;
import org.checkerframework.framework.qual.TypeUseLocation;
import org.jspecify.annotations.NullMarked;
