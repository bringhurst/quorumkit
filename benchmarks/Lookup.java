// Time the same file lookups as benchmarks/sharding.cpp with the installed JAR.
import java.math.BigInteger;
import java.util.ArrayList;
import java.util.Locale;
import org.quorumkit.sharding.Range;
import org.quorumkit.sharding.Ring;
import org.quorumkit.sharding.Row;

class Lookup {
  private record Query(long key, long group) {}

  private static void measure(int count) {
    var rows = new ArrayList<Row>(count);
    for (int i = 0; i < count; i++) {
      rows.add(new Row(Range.partition(BigInteger.valueOf(count), i), i + 1, 1));
    }

    // An odd stride visits every slot once. The top 16 bits give the slot.
    var queries = new Query[65536];
    for (int i = 0; i < queries.length; i++) {
      long slot = (i * 40503L) % 65536;
      queries[i] = new Query((slot << 48) | i, 1 + slot / (65536 / count));
    }

    try (var ring = Ring.complete(rows)) {
      // Give the JVM time to compile the loop before collecting five samples.
      for (int pass = 0; pass < 105; pass++) {
        long start = System.nanoTime();
        for (var query : queries) {
          if (ring.lookup(query.key()).orElseThrow().group() != query.group()) {
            throw new AssertionError("Wrong owner for key " + Long.toUnsignedString(query.key()));
          }
        }

        double ns = (double) (System.nanoTime() - start) / queries.length;
        if (pass >= 100) {
          System.out.printf(Locale.ROOT, "Java %d %.2f ns/lookup%n", count, ns);
        }
      }
    }
  }

  public static void main(String[] args) {
    for (int count : new int[] {16, 256, 65536}) {
      measure(count);
    }
  }
}
