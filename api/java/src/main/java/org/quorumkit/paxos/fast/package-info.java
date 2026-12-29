/// Which applicant won the drawing? A and C heard Steve. B heard Shirley. Can two missing voters
/// still put Shirley on the sign? Try [FastPaxos] with five voters, three promises, three classic
/// votes and four fast votes. See Lamport, *Fast Paxos*, Figure 2.
///
/// Each group decides one command. Use honest voters with durable stores. Authenticate the sender
/// of each peer packet. Route an applicant's proposal to each voter in the right drawing and round.
/// Progress after a collision needs a stable coordinator and enough working voters for a new
/// prepare and a classic decision.
@NullMarked
@DefaultQualifier(value = NonNull.class, locations = TypeUseLocation.UPPER_BOUND)
package org.quorumkit.paxos.fast;

import org.checkerframework.checker.nullness.qual.NonNull;
import org.checkerframework.framework.qual.DefaultQualifier;
import org.checkerframework.framework.qual.TypeUseLocation;
import org.jspecify.annotations.NullMarked;
