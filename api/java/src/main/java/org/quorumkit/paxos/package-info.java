/// Can Bob recover a fee after losing his receipt? Give each peer its own [Journal]. Run one
/// drawing in slot 1 or use the prepared ballot for a whole log.
///
/// Start with [Paxos#majority] or name the peers who must answer with [VotingSets]. Open a [Client]
/// with [PaxosGroup#createClient] at each peer. Send commands to one peer with [Client#submit]. Ask
/// for the balance with [Client#readWithQuorum].
///
/// To drive the steps yourself, call [Replica#prepare] on one peer. Deliver the packets in each
/// [Step] to [Replica#receive] on their destinations. Once the proposer becomes a leader, it can
/// [submit commands][Replica#submit]. An applicant can collect a receipt when the matching command
/// appears in [Step#applied]. Match the applicant and request number on a retry.
///
/// The host chooses when to retry, who should try to lead and how to authenticate packets. Peers
/// can crash and messages can arrive late or twice. Keep membership fixed and give each disk one
/// writer. A full log holds up to 65,536 slots. Recovery replays it from the initial state.
/// [Checkpoint groups][Paxos#withCheckpoints] restore the saved state and fetch later votes in
/// pages of up to 256 entries. Each voter can hold 65,536 slots above its own cut. Advance that
/// window with [Replica#saveCheckpoint]. The last absolute slot is [Long#MAX_VALUE].
@NullMarked
@DefaultQualifier(value = NonNull.class, locations = TypeUseLocation.UPPER_BOUND)
package org.quorumkit.paxos;

import org.checkerframework.checker.nullness.qual.NonNull;
import org.checkerframework.framework.qual.DefaultQualifier;
import org.checkerframework.framework.qual.TypeUseLocation;
import org.jspecify.annotations.NullMarked;
