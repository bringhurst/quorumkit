/// Share one replicated tree among configuration readers, registrations and lock contenders. Start
/// at [org.quorumkit.coordination.Coordination]. Only the service opens a replica.
@NullMarked
@DefaultQualifier(value = NonNull.class, locations = TypeUseLocation.UPPER_BOUND)
package org.quorumkit.coordination;

import org.checkerframework.checker.nullness.qual.NonNull;
import org.checkerframework.framework.qual.DefaultQualifier;
import org.checkerframework.framework.qual.TypeUseLocation;
import org.jspecify.annotations.NullMarked;
