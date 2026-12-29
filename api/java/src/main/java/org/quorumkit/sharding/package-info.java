/// Which group owns zero? A clockwise [org.quorumkit.sharding.Range] from `-1L` to `1` covers the
/// last key and zero. An empty [org.quorumkit.sharding.Ring] cache has no owner for either.
///
/// Keys, group IDs and assignment epochs use all 64 bits of a `long`. Order them with
/// [java.lang.Long#compareUnsigned] and print them with [java.lang.Long#toUnsignedString]. A full
/// ring has `2^64` keys. Use [java.math.BigInteger] for that count.
@NullMarked
@DefaultQualifier(value = NonNull.class, locations = TypeUseLocation.UPPER_BOUND)
package org.quorumkit.sharding;

import org.checkerframework.checker.nullness.qual.NonNull;
import org.checkerframework.framework.qual.DefaultQualifier;
import org.checkerframework.framework.qual.TypeUseLocation;
import org.jspecify.annotations.NullMarked;
