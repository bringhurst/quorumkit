/// What should the customer get back?
///
/// A counter can return its new total with [StateMachine#returningNewState]. If Ada wants the
/// previous name on her receipt, use [StateMachine#returningCustomResult]. A [Transition] pairs the
/// state to keep with the result to hand back. A [Codec] turns commands or snapshots into bytes and
/// back.
///
/// The protocol orders the commands. Replay that order from the same initial state and every peer
/// should print the same receipts.
@NullMarked
@DefaultQualifier(value = NonNull.class, locations = TypeUseLocation.UPPER_BOUND)
package org.quorumkit.machine;

import org.checkerframework.checker.nullness.qual.NonNull;
import org.checkerframework.framework.qual.DefaultQualifier;
import org.checkerframework.framework.qual.TypeUseLocation;
import org.jspecify.annotations.NullMarked;
