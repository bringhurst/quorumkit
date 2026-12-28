package org.quorumkit.raft;

import java.time.Duration;
import org.jspecify.annotations.NullMarked;

/// Can a probe time out during a quorum read? Put the shop's test events on the same timeline as
/// the voters. Schedule equal times in the order the host saw the events.
@NullMarked
public record ShopClock(SimulatedNetwork network) {
  public long now() {
    return network.nowMillis();
  }

  public Runnable schedule(long at, Runnable event) {
    return network.clock.schedule(at, event);
  }

  public void advance(long millis) {
    network.advanceTime(Duration.ofMillis(millis));
  }
}
