/// Alice changes Dave to Steve. Which name goes on her receipt?
///
/// [StateMachine#returningNewState] returns Steve. For the previous name, use
/// [StateMachine#returningCustomResult]. A [Transition] pairs the state to keep with the result to
/// hand back. A [Codec] turns commands or snapshots into bytes and back.
///
/// Each peer replays the same commands from the same initial state. Keep the rule deterministic and
/// print the receipt in the caller. Otherwise replay can print it a second time.
@NullMarked
@DefaultQualifier(value = NonNull.class, locations = TypeUseLocation.UPPER_BOUND)
package org.quorumkit.machine;

import org.checkerframework.checker.nullness.qual.NonNull;
import org.checkerframework.framework.qual.DefaultQualifier;
import org.checkerframework.framework.qual.TypeUseLocation;
import org.jspecify.annotations.NullMarked;
