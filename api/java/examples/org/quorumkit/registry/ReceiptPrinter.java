package org.quorumkit.registry;

import java.time.Duration;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.concurrent.TimeoutException;
import org.jspecify.annotations.NullMarked;
import org.quorumkit.registry.Till.Receipt;

/// A paper tray for the example. Adding a receipt to the tray is the whole effect. A real printer
/// would need to honor the same key across its own power cuts.
@NullMarked
public final class ReceiptPrinter {
  private record Key(String group, String customer, long number) {}

  private final LinkedHashMap<Key, Receipt> tray = new LinkedHashMap<>();

  public synchronized void printOnce(String group, Receipt receipt, Duration time)
      throws TimeoutException {
    if (!time.isPositive()) {
      throw new TimeoutException("No time to print");
    }

    var order = receipt.order();
    var key = new Key(group, order.customer(), order.number());
    var previous = tray.putIfAbsent(key, receipt);
    if (previous != null && !previous.equals(receipt)) {
      throw new IllegalArgumentException("Two receipts for one order");
    }
  }

  public synchronized List<Receipt> tray() {
    return List.copyOf(tray.values());
  }
}
