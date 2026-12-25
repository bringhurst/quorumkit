/// Who can announce the winner of the Moon drawing? On the path ABCDE, A, B and C vote. C
/// announces. D and E carry the news to A and B. See Ring Paxos, section 4.3, Algorithm 3.
///
/// Open one [Unicast] group for one slot. Its coordinator asks the voting segment for promises and
/// sends the full command on every hop. Check the immediate sender before calling
/// [Replica#receive]. Each voter needs one durable store. Peers can stop and recover. They must
/// follow the forwarding rule. Progress needs a working path and enough time for the packets and
/// disk writes to finish.
@NullMarked
@DefaultQualifier(value = NonNull.class, locations = TypeUseLocation.UPPER_BOUND)
package org.quorumkit.paxos.ring;

import org.checkerframework.checker.nullness.qual.NonNull;
import org.checkerframework.framework.qual.DefaultQualifier;
import org.checkerframework.framework.qual.TypeUseLocation;
import org.jspecify.annotations.NullMarked;
