/// Can B reach the printer when A can't? Ask B for help with a [org.quorumkit.swim.Swim] probe. A
/// relayed answer can point to trouble on the direct path. A miss tells A to suspect C. No
/// observation gives A a vote or permission to remove C. See SWIM §§3.1 and 4.
///
/// Assume honest peers. Check identities and endpoints against trusted inventory and authenticate
/// each hop. Use one monotone clock per observer. Pass node IDs, boot numbers, incarnations,
/// sequence numbers and clock readings as unsigned 64-bit values in Java `long` fields. Use
/// [java.lang.Long#compareUnsigned] to order them. Use nonnegative settings for durations and send
/// limits. Give each restart a new node ID and boot number.
@NullMarked
@DefaultQualifier(value = NonNull.class, locations = TypeUseLocation.UPPER_BOUND)
package org.quorumkit.swim;

import org.checkerframework.checker.nullness.qual.NonNull;
import org.checkerframework.framework.qual.DefaultQualifier;
import org.checkerframework.framework.qual.TypeUseLocation;
import org.jspecify.annotations.NullMarked;
