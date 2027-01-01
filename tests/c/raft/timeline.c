// A clock jump for the fee book must also wake the Registry's printer.
#include "quorumkit/raft/timeline.h"

#include <assert.h>
#include <stddef.h>
#include <string.h>

typedef quorumkit_raft_timeline Clock;

static uint64_t Join(Clock* clock, const char* name) {
  uint64_t id;
  assert(quorumkit_raft_timeline_join(clock, name, 42, &id) == QUORUMKIT_RAFT_SIM_OK);
  return id;
}

static uint64_t Send(Clock* clock, uint64_t group, const char* from, const char* to) {
  uint64_t ticket;
  assert(quorumkit_raft_timeline_transmit(clock, group, from, to, 0, &ticket) == QUORUMKIT_RAFT_SIM_OK);
  return ticket;
}

static void Expect(Clock* clock, uint64_t time, uint64_t ticket, bool dropped) {
  quorumkit_raft_event event;
  assert(quorumkit_raft_timeline_next(clock, time, &event) == QUORUMKIT_RAFT_SIM_OK);
  assert(event.ticket == ticket && event.time_ms == time && event.dropped == dropped);
}

static void SameNames(void) {
  Clock* clock;
  assert(quorumkit_raft_timeline_open(100, &clock) == QUORUMKIT_RAFT_SIM_OK);
  const uint64_t fees = Join(clock, "fees");
  const uint64_t copies = Join(clock, "copies");
  uint64_t duplicate = 0;
  assert(quorumkit_raft_timeline_join(clock, "fees", 7, &duplicate) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(duplicate == 0);

  // The first packet in each group takes 10 ms with seed 42. The timer
  // between them wins only the second race. A canceled timer stays gone.
  char south[] = "south";
  const uint64_t payment = Send(clock, fees, "north", south);
  memset(south, 0, sizeof(south));

  uint64_t timer, canceled;
  assert(quorumkit_raft_timeline_schedule(clock, 110, &timer) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_timeline_schedule(clock, 105, &canceled) == QUORUMKIT_RAFT_SIM_OK);
  const uint64_t print = Send(clock, copies, "north", "south");
  assert(quorumkit_raft_timeline_cancel(clock, canceled) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_timeline_cancel(clock, canceled) == QUORUMKIT_RAFT_SIM_EMPTY);

  quorumkit_raft_event out = {0};
  assert(quorumkit_raft_timeline_next(clock, 109, &out) == QUORUMKIT_RAFT_SIM_EMPTY);
  assert(quorumkit_raft_timeline_next(clock, 108, &out) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(out.ticket == 0);

  // Isolate south during the flight. Its namesake can still print.
  assert(quorumkit_raft_timeline_isolate(clock, fees, "south") == QUORUMKIT_RAFT_SIM_OK);
  bool isolated;
  assert(quorumkit_raft_timeline_isolated(clock, fees, "south", &isolated) == QUORUMKIT_RAFT_SIM_OK && isolated);
  assert(quorumkit_raft_timeline_isolated(clock, copies, "south", &isolated) == QUORUMKIT_RAFT_SIM_OK && !isolated);

  // Only the payment belongs to this group. A cut decides its fate at delivery.
  uint64_t packets;
  assert(quorumkit_raft_timeline_in_flight(clock, fees, &packets) == QUORUMKIT_RAFT_SIM_OK && packets == 1);
  Expect(clock, 110, payment, true);
  assert(quorumkit_raft_timeline_in_flight(clock, fees, &packets) == QUORUMKIT_RAFT_SIM_OK && packets == 0);
  Expect(clock, 110, timer, false);

  // Post overdue work while another event is ready. Time cannot go back.
  assert(quorumkit_raft_timeline_schedule(clock, 1, &timer) == QUORUMKIT_RAFT_SIM_OK);
  Expect(clock, 110, print, false);
  Expect(clock, 110, timer, false);

  uint64_t blocked = 0;
  assert(quorumkit_raft_timeline_transmit(clock, fees, "south", "north", 70, &blocked) == QUORUMKIT_RAFT_SIM_EMPTY);
  assert(quorumkit_raft_timeline_transmit(clock, fees, "north", "south", 90, &blocked) == QUORUMKIT_RAFT_SIM_EMPTY);
  assert(quorumkit_raft_timeline_heal(clock, fees) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_timeline_cut(clock, fees, "north", "south") == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_timeline_transmit(clock, fees, "north", "south", 0, &blocked) == QUORUMKIT_RAFT_SIM_EMPTY);
  assert(blocked == 0);

  // Blocked sends used none of the delay stream. The reply takes 1 ms.
  const uint64_t reply = Send(clock, fees, "south", "north");
  Expect(clock, 111, reply, false);
  quorumkit_raft_timeline_close(clock);
}

static void NewHistory(void) {
  Clock* clock;
  assert(quorumkit_raft_timeline_open(0, &clock) == QUORUMKIT_RAFT_SIM_OK);
  const uint64_t old = Join(clock, "fees");
  const uint64_t stale = Send(clock, old, "north", "south");
  assert(quorumkit_raft_timeline_leave(clock, old) == QUORUMKIT_RAFT_SIM_OK);

  const uint64_t fresh = Join(clock, "fees");
  assert(fresh != old);
  assert(quorumkit_raft_timeline_heal(clock, old) == QUORUMKIT_RAFT_SIM_INVALID);
  const uint64_t current = Send(clock, fresh, "north", "south");
  Expect(clock, 10, stale, true);
  Expect(clock, 10, current, false);
  quorumkit_raft_timeline_close(clock);
}

static void CancelPacket(void) {
  Clock* clock;
  assert(quorumkit_raft_timeline_open(0, &clock) == QUORUMKIT_RAFT_SIM_OK);
  const uint64_t fees = Join(clock, "fees");
  const uint64_t copies = Join(clock, "copies");

  // The first sends in both groups tie. Cancel only the payment. The
  // next payment still uses the second delay in its own stream.
  const uint64_t canceled = Send(clock, fees, "north", "south");
  const uint64_t print = Send(clock, copies, "north", "south");
  assert(quorumkit_raft_timeline_cancel(clock, canceled) == QUORUMKIT_RAFT_SIM_OK);
  uint64_t count;
  assert(quorumkit_raft_timeline_in_flight(clock, fees, &count) == QUORUMKIT_RAFT_SIM_OK && count == 0);
  assert(quorumkit_raft_timeline_in_flight(clock, copies, &count) == QUORUMKIT_RAFT_SIM_OK && count == 1);

  const uint64_t retry = Send(clock, fees, "north", "south");
  Expect(clock, 1, retry, false);
  Expect(clock, 10, print, false);
  assert(quorumkit_raft_timeline_cancel(clock, print) == QUORUMKIT_RAFT_SIM_EMPTY);
  quorumkit_raft_timeline_close(clock);
}

// Two packets take 20 and 12 ms to send. A reply and a second group
// can still use the same names while both packets wait on the ferry.
static void LinkTime(void) {
  Clock* clock;
  assert(quorumkit_raft_timeline_open(100, &clock) == QUORUMKIT_RAFT_SIM_OK);
  const uint64_t fees = Join(clock, "fees");
  const uint64_t prints = Join(clock, "prints");
  uint64_t image, next, alarm;
  assert(quorumkit_raft_timeline_transmit(clock, fees, "a", "b", 20, &image) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_timeline_schedule(clock, 130, &alarm) == QUORUMKIT_RAFT_SIM_OK);
  uint64_t invalid = 0;
  assert(quorumkit_raft_timeline_transmit(clock, fees, "a", "b", UINT64_MAX - 120, &invalid) ==
         QUORUMKIT_RAFT_SIM_INVALID);
  assert(invalid == 0);
  assert(quorumkit_raft_timeline_transmit(clock, fees, "a", "b", 12, &next) == QUORUMKIT_RAFT_SIM_OK);
  const uint64_t reply = Send(clock, fees, "b", "a");
  const uint64_t print = Send(clock, prints, "a", "b");

  // The first three draws are 10, 1 and 8 ms. The bad duration used
  // neither a ticket nor a draw. The timer loses the tie with the image.
  assert(next == alarm + 1);
  Expect(clock, 108, reply, false);
  Expect(clock, 110, print, false);
  Expect(clock, 130, image, false);
  Expect(clock, 130, alarm, false);
  assert(quorumkit_raft_timeline_cut(clock, fees, "a", "b") == QUORUMKIT_RAFT_SIM_OK);
  Expect(clock, 133, next, true);

  assert(quorumkit_raft_timeline_heal(clock, fees) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_timeline_transmit(clock, fees, "a", "b", 50, &image) == QUORUMKIT_RAFT_SIM_OK);
  assert(quorumkit_raft_timeline_cancel(clock, image) == QUORUMKIT_RAFT_SIM_OK);
  const uint64_t retry = Send(clock, fees, "a", "b");
  Expect(clock, 188, retry, false);
  quorumkit_raft_timeline_close(clock);
}

static void Replay(void) {
  // Replay the original Java packet clock with one packet in flight.
  // The next send starts at the previous packet's delivery time.
  const unsigned delays[] = {10, 1, 8, 10, 5, 12, 2, 7, 8, 7, 10, 11, 13, 6, 10, 7};
  Clock* clock;
  assert(quorumkit_raft_timeline_open(0, &clock) == QUORUMKIT_RAFT_SIM_OK);
  const uint64_t fees = Join(clock, "fees");
  uint64_t now = 0;
  for (size_t i = 0; i < sizeof(delays) / sizeof(delays[0]); ++i) {
    const uint64_t ticket = Send(clock, fees, "north", "west");
    now += delays[i];
    Expect(clock, now, ticket, false);
  }

  quorumkit_raft_timeline_close(clock);
}

static void Limits(void) {
  Clock* clock;
  assert(quorumkit_raft_timeline_open(0, NULL) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_timeline_open(UINT64_MAX, &clock) == QUORUMKIT_RAFT_SIM_OK);
  uint64_t ticket = 0;
  assert(quorumkit_raft_timeline_join(clock, "", 1, &ticket) == QUORUMKIT_RAFT_SIM_INVALID);
  const uint64_t fees = Join(clock, "fees");
  assert(quorumkit_raft_timeline_transmit(clock, fees, "a", "b", 0, &ticket) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_timeline_cut(clock, fees, NULL, "b") == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_timeline_schedule(NULL, 0, &ticket) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(quorumkit_raft_timeline_schedule(clock, 0, NULL) == QUORUMKIT_RAFT_SIM_INVALID);
  assert(ticket == 0);

  // The last tick can still hold a timer. An empty queue at that tick
  // must leave the output alone and never report a second delivery.
  assert(quorumkit_raft_timeline_schedule(clock, 0, &ticket) == QUORUMKIT_RAFT_SIM_OK);
  Expect(clock, UINT64_MAX, ticket, false);

  quorumkit_raft_event last = {.ticket = ticket};
  assert(quorumkit_raft_timeline_next(clock, UINT64_MAX, &last) == QUORUMKIT_RAFT_SIM_EMPTY);
  assert(last.ticket == ticket);
  quorumkit_raft_timeline_close(clock);
}

int main(void) {
  SameNames();
  NewHistory();
  CancelPacket();
  LinkTime();
  Replay();
  Limits();
  return 0;
}
