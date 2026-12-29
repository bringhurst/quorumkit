/// Can a reader finish a write? Run the inspection board on a fixed group with
/// [org.quorumkit.abd.Abd]. Each peer stores one name and its tag. A read copies the highest pair
/// it finds to a majority before returning. See Attiya, Bar-Noy and Dolev, section 4. For multiple
/// writers, see Lynch and Shvartsman, section 4.1. Both concurrent writes can succeed.
///
/// Give each peer one owner, one durable store and an authenticated identity. A write whose reply
/// was lost can still take effect. Keep the same group, initial bytes, encoding and writer policy
/// on every restart. Stop a peer that lost its disk. Progress needs retries and enough reachable
/// servers.
@NullMarked
@DefaultQualifier(value = NonNull.class, locations = TypeUseLocation.UPPER_BOUND)
package org.quorumkit.abd;

import org.checkerframework.checker.nullness.qual.NonNull;
import org.checkerframework.framework.qual.DefaultQualifier;
import org.checkerframework.framework.qual.TypeUseLocation;
import org.jspecify.annotations.NullMarked;
