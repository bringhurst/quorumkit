/// Who signed the winning name? Check an untrusted [Certificate] against the [Drawing] you entered.
/// Use [Verifier] offline with the same keys a live customer would use. See Lamport, *Byzantizing
/// Paxos by Refinement*, sections 5 and 6.1.
///
/// Each drawing has 3f + 1 fixed voters. At most f identities may lie throughout the drawing. An
/// honest voter protects its key and saves its vote before signing. Use the customer's trusted
/// drawing and enroll distinct Ed25519 and ML-DSA-65 keys per voter. A decision says who won.
/// Charging the customer needs a separate receipt from the till.
@NullMarked
@DefaultQualifier(value = NonNull.class, locations = TypeUseLocation.UPPER_BOUND)
package org.quorumkit.bpcon;

import org.checkerframework.checker.nullness.qual.NonNull;
import org.checkerframework.framework.qual.DefaultQualifier;
import org.checkerframework.framework.qual.TypeUseLocation;
import org.jspecify.annotations.NullMarked;
