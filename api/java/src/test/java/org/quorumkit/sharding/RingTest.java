package org.quorumkit.sharding;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.math.BigInteger;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.Executors;
import org.jspecify.annotations.NullMarked;
import org.junit.jupiter.api.Test;

/// Who owns the key after Long.MAX_VALUE? Check both sides of the sign bit and the wrap to zero.
@NullMarked
class RingTest {
  private static final BigInteger SIZE = BigInteger.ONE.shiftLeft(64);
  private static final Range FULL = new Range(0, 0);
  private static final Row FIRST = new Row(new Range(0, 4), 1, 7);
  private static final Row MIDDLE = new Row(new Range(4, 8), 2, 7);
  private static final Row LAST = new Row(new Range(8, 0), 3, 7);

  @Test
  void aRangeCanCrossZero() {
    var wrap = new Range(-1L, 1);
    assertTrue(wrap.within(FULL));
    assertFalse(FULL.within(wrap));
    assertTrue(wrap.contains(-1L));
    assertTrue(wrap.contains(0));
    assertFalse(wrap.contains(1));
    assertEquals(BigInteger.TWO, wrap.width());
    assertEquals(SIZE, FULL.width());
    assertEquals(SIZE.subtract(BigInteger.ONE), new Range(0, -1L).width());

    var children = wrap.split(0);
    assertEquals(List.of(new Range(-1L, 0), new Range(0, 1)), children);
    assertFalse(children.getFirst().overlaps(children.getLast()));
    assertEquals(wrap, children.getFirst().join(children.getLast()));
    assertThrows(IllegalArgumentException.class, () -> wrap.split(-1L));
    assertThrows(IllegalArgumentException.class, () -> wrap.split(1));
    assertThrows(IllegalArgumentException.class, () -> wrap.join(new Range(1, 0)));
    assertThrows(IllegalArgumentException.class, () -> wrap.join(new Range(2, 3)));
  }

  @Test
  void theLastPartitionCanStartAtTheLastKey() {
    assertEquals(FULL, Range.partition(BigInteger.ONE, 0));
    assertEquals(new Range(-1L, 0), Range.partition(SIZE, -1L));
    assertEquals(new Range(-1L, 0), Range.partition(SIZE.subtract(BigInteger.ONE), -2L));
    assertThrows(IllegalArgumentException.class, () -> Range.partition(BigInteger.ZERO, 0));
    assertThrows(
        IllegalArgumentException.class, () -> Range.partition(SIZE.add(BigInteger.ONE), 0));
    assertThrows(IllegalArgumentException.class, () -> Range.partition(BigInteger.TWO, -1L));
    assertThrows(IllegalArgumentException.class, () -> Range.partition(BigInteger.TWO, 2));
  }

  @Test
  void eachCutBelongsToTheNextRow() {
    for (int count = 1; count <= 12; count++) {
      var n = BigInteger.valueOf(count);
      var shares = SIZE.divideAndRemainder(n);
      var rows = new ArrayList<Row>();

      for (int i = 0; i < count; i++) {
        // Count the rows before i that received an extra key.
        var index = BigInteger.valueOf(i);
        var cut = shares[0].multiply(index).add(index.min(shares[1]));
        var width = i < shares[1].intValueExact() ? shares[0].add(BigInteger.ONE) : shares[0];
        var end = cut.add(width);
        var range = Range.partition(n, i);
        assertEquals(new Range(cut.longValue(), end.longValue()), range);
        assertEquals(width, range.width());

        rows.add(new Row(range, i, -1L));
      }

      try (var map = Ring.complete(rows.reversed())) {
        for (var row : rows) {
          assertEquals(row, map.lookup(row.range().start()).orElseThrow());
          assertEquals(row, map.lookup(row.range().stop() - 1).orElseThrow());
        }

        // Compare stops as unsigned words. A signed sort moves the high half before zero.
        rows.sort((a, b) -> Long.compareUnsigned(a.range().stop(), b.range().stop()));
        assertEquals(rows, map.overlaps(FULL));
      }
    }
  }

  @Test
  void aCacheCanMiss() {
    var third = new Row(new Range(8, 12), 3, 7);
    try (var cache = Ring.cache(List.of(FIRST, third));
        var empty = Ring.cache(List.of())) {
      assertTrue(empty.lookup(0).isEmpty());
      assertTrue(empty.overlaps(FULL).isEmpty());
      assertTrue(cache.lookup(4).isEmpty());
      assertTrue(cache.lookup(-1L).isEmpty());
      assertEquals(List.of(third), cache.overlaps(new Range(10, 0)));
    }

    assertThrows(IllegalArgumentException.class, () -> openMap(List.of(FIRST, third)));
    assertThrows(IllegalArgumentException.class, () -> openMap(List.of()));
    assertThrows(IllegalArgumentException.class, () -> openCache(List.of(LAST, third)));
    assertThrows(IllegalArgumentException.class, () -> openCache(List.of(FIRST, FIRST)));
  }

  private static void openMap(List<Row> rows) {
    try (var map = Ring.complete(rows)) {
      throw new AssertionError(map.overlaps(FULL));
    }
  }

  private static void openCache(List<Row> rows) {
    try (var cache = Ring.cache(rows)) {
      throw new AssertionError(cache.overlaps(FULL));
    }
  }

  @Test
  void aMoveInvalidatesTheMerge() {
    var old = new Row(FULL, 7, 2);
    var left = new Row(new Range(0, Long.MIN_VALUE), 7, 3);
    var right = new Row(new Range(Long.MIN_VALUE, 0), 9, 4);
    var parent = new Row(FULL, 7, 6);

    try (var map = Ring.complete(List.of(old));
        var halves = map.split(old, left, right);
        var moved = halves.reassign(right, 8, 5)) {
      assertEquals(old, map.lookup(-1L).orElseThrow());
      assertEquals(left, halves.lookup(Long.MAX_VALUE).orElseThrow());
      assertEquals(right, halves.lookup(Long.MIN_VALUE).orElseThrow());
      assertEquals(List.of(right, left), halves.overlaps(FULL));

      assertThrows(IllegalArgumentException.class, () -> mergeStale(moved, left, right, parent));
      var current = moved.lookup(-1L).orElseThrow();
      try (var merged = moved.merge(left, current, parent)) {
        assertEquals(parent, merged.lookup(-1L).orElseThrow());
        assertEquals(parent, merged.lookup(0).orElseThrow());
        assertFalse(parent.allows(0, old.atTerm(90), 90, /* retired= */ false));
      }
    }
  }

  private static void mergeStale(Ring moved, Row left, Row right, Row parent) {
    try (var merged = moved.merge(left, right, parent)) {
      throw new AssertionError(merged.overlaps(FULL));
    }
  }

  @Test
  void aLateCorrectionCannotReachTheNewOwner() {
    var old = new Row(new Range(1042, 1046), 7, 2);
    var neighbor = new Row(new Range(1046, 0), 9, 2);
    var delayed = old.atTerm(90);
    assertTrue(old.allows(1042, delayed, 90, /* retired= */ false));
    assertFalse(old.allows(1042, delayed, 90, /* retired= */ true));

    try (var prior = Ring.cache(List.of(old, neighbor));
        var changed = prior.reassign(old, 9, 3)) {
      var current = changed.lookup(1042).orElseThrow();
      assertEquals(new Row(old.range(), 9, 3), current);
      assertEquals(old, prior.lookup(1042).orElseThrow());
      assertEquals(neighbor, changed.lookup(1046).orElseThrow());
      assertTrue(changed.lookup(1041).isEmpty());

      // The new group starts at term one. The old group's term 90 has no weight here.
      assertFalse(current.allows(1042, delayed, 1, /* retired= */ false));
      assertTrue(current.allows(1042, current.atTerm(1), 1, /* retired= */ false));
      assertFalse(current.allows(1046, current.atTerm(1), 1, /* retired= */ false));
      assertThrows(IllegalArgumentException.class, () -> move(changed, old, 4));
      assertThrows(IllegalArgumentException.class, () -> move(changed, current, 3));
    }
  }

  private static void move(Ring map, Row row, long generation) {
    try (var changed = map.reassign(row, 5, generation)) {
      throw new AssertionError(changed.overlaps(FULL));
    }
  }

  @Test
  void aHitOutlivesItsIndex() throws Exception {
    var input = new ArrayList<>(List.of(LAST, FIRST, MIDDLE));
    Ring closed;
    List<Row> hits;
    Row owner;
    try (var map = Ring.complete(input);
        var reader = Executors.newSingleThreadExecutor()) {
      input.clear();
      owner = reader.submit(() -> map.lookup(-1L).orElseThrow()).get();
      hits = map.overlaps(new Range(6, 10));
      closed = map;
    }

    assertEquals(LAST, owner);
    assertEquals(List.of(LAST, MIDDLE), hits);
    closed.close();
    assertThrows(IllegalStateException.class, () -> closed.lookup(0));
    assertThrows(IllegalStateException.class, () -> closed.overlaps(FULL));
  }
}
