#include <assert.h>
#include <pthread.h>
#include <string.h>

#include "quorumkit/swim.h"

// Can a late alarm mark the printer dead after it answered a suspicion?
// Run three detectors. Lose a ping, get a reply through B and pause A
// on its next probe. Replay A's alarm after C advances its incarnation.
static const quorumkit_swim_options options = {1, 7, 3, 10, 20, 3, 2};
static const quorumkit_swim_report others[] = {{2, 0, QUORUMKIT_SWIM_ALIVE}, {3, 0, QUORUMKIT_SWIM_ALIVE}};

static quorumkit_swim* open_desk(uint64_t node) {
  quorumkit_swim_options local = options;
  local.node = node;

  quorumkit_swim_report rows[] = {others[0], others[1]};
  if (node != 1) {
    rows[node - 2].subject = 1;
  }

  quorumkit_swim* desk;
  quorumkit_swim_step step;
  assert(quorumkit_swim_open(&local, 0, rows, 2, &desk, &step) == QUORUMKIT_SWIM_OK);
  assert(step.change_count == 2 && step.incarnation == 0);
  assert(!step.packet_count && !step.timer_count && !step.result);
  return desk;
}

static void deliver(quorumkit_swim* desk, uint64_t now, uint64_t sender, uint64_t to, quorumkit_swim_step* step) {
  assert(step->packet_count == 1 && step->packets[0].to == to);
  const quorumkit_swim_packet packet = step->packets[0];
  assert(quorumkit_swim_receive(desk, now, sender, packet.data, packet.size, step) == QUORUMKIT_SWIM_OK);
}

static void probe_printer(void) {
  quorumkit_swim* a = open_desk(1);
  quorumkit_swim* b = open_desk(2);
  quorumkit_swim* c = open_desk(3);
  quorumkit_swim_step step;
  uint64_t helper = 2;

  assert(quorumkit_swim_probe(a, 10, 3, &helper, 1, &step) == QUORUMKIT_SWIM_OK);
  helper = 0;
  assert(step.packet_count == 1 && step.packets[0].to == 3 && step.packets[0].size == 72);
  assert(memcmp(step.packets[0].data, "SWIM1", 5) == 0);
  assert(step.timer_count == 1 && step.timers[0].kind == QUORUMKIT_SWIM_ASK);
  const quorumkit_swim_timer direct = step.timers[0];
  assert(direct.observer == 1 && direct.boot == 7 && direct.subject == 3 && direct.sequence == 1 && direct.due == 13);

  assert(quorumkit_swim_timeout(a, 13, step.timers, &step) == QUORUMKIT_SWIM_OK);
  assert(step.timer_count == 1 && step.timers[0].kind == QUORUMKIT_SWIM_DEADLINE && step.timers[0].due == 20);
  deliver(b, 14, 1, 2, &step);
  deliver(c, 15, 2, 3, &step);
  deliver(b, 16, 3, 2, &step);
  deliver(a, 17, 2, 1, &step);
  assert(!step.timer_count && !step.change_count && !step.packet_count);
  assert(step.result && step.result->outcome == QUORUMKIT_SWIM_RELAYED && step.result->via == 2);
  assert(step.result->observer == 1 && step.result->subject == 3 && step.result->incarnation == 0);
  assert(step.result->boot == 7 && step.result->sequence == 1);
  assert(step.result->started == 10 && step.result->deadline == 20 && step.result->observed_at == 17);

  assert(quorumkit_swim_probe(a, 20, 3, NULL, 0, &step) == QUORUMKIT_SWIM_OK);
  assert(quorumkit_swim_timeout(a, 31, &direct, &step) == QUORUMKIT_SWIM_OK);
  assert(!step.result && step.timer_count == 1 && step.timers[0].sequence == 2);
  assert(quorumkit_swim_timeout(a, 36, step.timers, &step) == QUORUMKIT_SWIM_OK);
  assert(step.result && step.result->outcome == QUORUMKIT_SWIM_MISSED && step.result->sequence == 2);
  assert(step.result->deadline == 30 && step.result->observed_at == 36 && !step.packet_count);
  assert(step.change_count == 1 && step.changes[0].report.state == QUORUMKIT_SWIM_SUSPECT);
  assert(step.timer_count == 1 && step.timers[0].kind == QUORUMKIT_SWIM_EXPIRE);
  const quorumkit_swim_timer alarm = step.timers[0];
  assert(alarm.subject == 3 && alarm.incarnation == 0 && alarm.due == 56);

  // Let C learn about the suspicion on the next ping. Cut its reply
  // at every byte before giving A the complete packet.
  assert(quorumkit_swim_probe(a, 40, 3, NULL, 0, &step) == QUORUMKIT_SWIM_OK);
  assert(step.timer_count == 2);
  quorumkit_swim_step reply = step;
  deliver(c, 41, 1, 3, &reply);
  assert(reply.incarnation == 1 && reply.packet_count == 1);
  const quorumkit_swim_packet ack = reply.packets[0];
  for (size_t i = 0; i < ack.size; ++i) {
    assert(quorumkit_swim_receive(a, 42, 3, ack.data, i, &step) == QUORUMKIT_SWIM_INVALID);
  }
  assert(quorumkit_swim_receive(a, 42, 2, ack.data, ack.size, &step) == QUORUMKIT_SWIM_INVALID);
  assert(step.timer_count == 2 && step.timers[0].due == 43 && step.timers[1].due == 56);
  assert(step.packet_count == 1 && step.packets[0].data[13] == 0);

  assert(quorumkit_swim_receive(a, 42, 3, ack.data, ack.size, &step) == QUORUMKIT_SWIM_OK);
  assert(step.result && step.result->outcome == QUORUMKIT_SWIM_DIRECT && step.result->incarnation == 0);
  assert(step.change_count == 1 && !step.timer_count);
  const quorumkit_swim_view row = step.changes[0];
  assert(row.observer == 1 && row.observed_at == 42 && row.report.subject == 3);
  assert(row.report.incarnation == 1 && row.report.state == QUORUMKIT_SWIM_ALIVE);
  assert(quorumkit_swim_timeout(a, 56, &alarm, &step) == QUORUMKIT_SWIM_OK);
  assert(!step.result && !step.change_count && !step.timer_count);

  const quorumkit_swim_report left = {3, 1, QUORUMKIT_SWIM_LEFT};
  assert(quorumkit_swim_notice(a, 60, &left, &step) == QUORUMKIT_SWIM_OK);
  assert(step.change_count == 1 && step.changes[0].report.state == QUORUMKIT_SWIM_LEFT);
  assert(quorumkit_swim_notice(a, 61, &row.report, &step) == QUORUMKIT_SWIM_OK);
  assert(!step.change_count);
  assert(quorumkit_swim_probe(a, 70, 3, NULL, 0, &step) == QUORUMKIT_SWIM_INVALID);

  assert(quorumkit_swim_close(a) == QUORUMKIT_SWIM_OK);
  assert(quorumkit_swim_close(b) == QUORUMKIT_SWIM_OK);
  assert(quorumkit_swim_close(c) == QUORUMKIT_SWIM_OK);
}

// Reopen from discovery with new IDs. All three due times and the
// probe sequence repeat. Hold both replies across the observer change.
static void restart_observer(void) {
  quorumkit_swim* a = open_desk(1);
  quorumkit_swim* b = open_desk(2);
  quorumkit_swim* c = open_desk(3);
  const quorumkit_swim_report suspect = {3, 0, QUORUMKIT_SWIM_SUSPECT};
  quorumkit_swim_step step;
  assert(quorumkit_swim_notice(a, 0, &suspect, &step) == QUORUMKIT_SWIM_OK);
  const quorumkit_swim_timer alarm = step.timers[0];
  const uint64_t helper = 2;
  assert(quorumkit_swim_probe(a, 10, 3, &helper, 1, &step) == QUORUMKIT_SWIM_OK);
  const quorumkit_swim_timer early = step.timers[0];
  deliver(c, 11, 1, 3, &step);

  // The next call on C ends the borrow of this direct reply.
  uint8_t ack[QUORUMKIT_SWIM_MAX_PACKET];
  assert(step.incarnation == 1 && step.packet_count == 1 && step.packets[0].to == 1);
  const size_t size = step.packets[0].size;
  assert(size <= sizeof(ack));
  memcpy(ack, step.packets[0].data, size);
  assert(quorumkit_swim_timeout(a, 13, &early, &step) == QUORUMKIT_SWIM_OK);
  const quorumkit_swim_timer last = step.timers[0];
  deliver(b, 14, 1, 2, &step);
  deliver(c, 15, 2, 3, &step);
  deliver(b, 16, 3, 2, &step);
  assert(step.packet_count == 1 && step.packets[0].to == 1);
  const quorumkit_swim_packet relay = step.packets[0];
  assert(quorumkit_swim_close(a) == QUORUMKIT_SWIM_OK);
  assert(quorumkit_swim_close(c) == QUORUMKIT_SWIM_OK);

  quorumkit_swim_options fresh = options;
  fresh.node = 6;
  fresh.boot = 17;
  const quorumkit_swim_report rows[] = {others[0], suspect};
  assert(quorumkit_swim_open(&fresh, 0, rows, 2, &a, &step) == QUORUMKIT_SWIM_OK);
  assert(quorumkit_swim_probe(a, 10, 3, &helper, 1, &step) == QUORUMKIT_SWIM_OK);
  const quorumkit_swim_timer ask = step.timers[0];
  assert(quorumkit_swim_timeout(a, 13, &early, &step) == QUORUMKIT_SWIM_OK);
  assert(!step.packet_count && !step.result && step.timers[0].kind == QUORUMKIT_SWIM_ASK);
  assert(quorumkit_swim_timeout(a, 13, &ask, &step) == QUORUMKIT_SWIM_OK);
  const quorumkit_swim_timer deadline = step.timers[0];
  assert(deadline.due == 20 && last.due == 20 && alarm.due == 20);
  assert(quorumkit_swim_receive(a, 17, 3, ack, size, &step) == QUORUMKIT_SWIM_INVALID);
  assert(quorumkit_swim_receive(a, 17, 2, relay.data, relay.size, &step) == QUORUMKIT_SWIM_INVALID);
  assert(quorumkit_swim_close(b) == QUORUMKIT_SWIM_OK);

  assert(quorumkit_swim_timeout(a, 20, &last, &step) == QUORUMKIT_SWIM_OK);
  assert(!step.result && !step.change_count && step.timer_count == 2);
  assert(quorumkit_swim_timeout(a, 20, &alarm, &step) == QUORUMKIT_SWIM_OK);
  assert(!step.result && !step.change_count && step.timer_count == 2);
  assert(step.timers[0].boot == 17 && step.timers[1].observer == 6);

  // Discovery independently confirms incarnation one. The miss still
  // belongs to the older sample and cannot change the fresh report.
  const quorumkit_swim_report alive = {3, 1, QUORUMKIT_SWIM_ALIVE};
  assert(quorumkit_swim_notice(a, 20, &alive, &step) == QUORUMKIT_SWIM_OK);
  assert(step.change_count == 1 && step.changes[0].report.incarnation == 1);
  assert(quorumkit_swim_timeout(a, 20, &deadline, &step) == QUORUMKIT_SWIM_OK);
  assert(step.result && step.result->outcome == QUORUMKIT_SWIM_MISSED && step.result->observer == 6);
  assert(step.result->boot == 17 && step.result->sequence == 1 && step.result->incarnation == 0);
  assert(!step.timer_count && !step.change_count);
  assert(quorumkit_swim_close(a) == QUORUMKIT_SWIM_OK);
}

static void full_desk(void) {
  quorumkit_swim_report rows[QUORUMKIT_SWIM_MAX_PEERS];
  for (size_t i = 0; i < QUORUMKIT_SWIM_MAX_PEERS; ++i) {
    rows[i] = (quorumkit_swim_report){i, UINT64_MAX - i, QUORUMKIT_SWIM_SUSPECT};
  }

  quorumkit_swim_options local = options;
  local.node = UINT64_MAX;
  local.boot = UINT64_MAX;
  local.room = 64;
  quorumkit_swim* desk;
  quorumkit_swim_step step;
  assert(quorumkit_swim_open(&local, 0, rows, QUORUMKIT_SWIM_MAX_PEERS, &desk, &step) == QUORUMKIT_SWIM_OK);
  assert(step.change_count == QUORUMKIT_SWIM_MAX_PEERS && step.changes[0].report.incarnation == UINT64_MAX);

  uint64_t helpers[QUORUMKIT_SWIM_MAX_HELPERS];
  for (size_t i = 0; i < QUORUMKIT_SWIM_MAX_HELPERS; ++i) {
    helpers[i] = i + 1;
  }

  assert(quorumkit_swim_probe(desk, 1, 0, helpers, QUORUMKIT_SWIM_MAX_HELPERS, &step) == QUORUMKIT_SWIM_OK);
  assert(step.timer_count == QUORUMKIT_SWIM_MAX_PEERS + 1 && step.timers[0].boot == UINT64_MAX);
  assert(quorumkit_swim_timeout(desk, 4, step.timers, &step) == QUORUMKIT_SWIM_OK);
  assert(step.packet_count == QUORUMKIT_SWIM_MAX_HELPERS);
  for (size_t i = 0; i < step.packet_count; ++i) {
    assert(step.packets[i].to == helpers[i]);
    assert(step.packets[i].size == (i < 2 ? 72 : 55));
  }

  assert(quorumkit_swim_timeout(desk, 11, step.timers, &step) == QUORUMKIT_SWIM_OK);
  assert(step.result && step.result->incarnation == UINT64_MAX);
  assert(!step.change_count && step.timer_count == QUORUMKIT_SWIM_MAX_PEERS);
  for (size_t i = 0; i < 64; ++i) {
    assert(step.timers[0].subject == i && step.timers[0].due == 20);
    assert(quorumkit_swim_timeout(desk, 20, step.timers, &step) == QUORUMKIT_SWIM_OK);
    assert(step.change_count == 1 && step.changes[0].report.state == QUORUMKIT_SWIM_DEAD);
  }

  assert(quorumkit_swim_probe(desk, 21, 64, NULL, 0, &step) == QUORUMKIT_SWIM_OK);
  assert(step.packet_count == 1 && step.packets[0].size == QUORUMKIT_SWIM_MAX_PACKET);
  assert(step.packets[0].data[14] == 64);

  // Give the receiver one row for the sender and all 64 subjects.
  // It must read the last report before answering the ping.
  local.node = 64;
  for (size_t i = 0; i < 64; ++i) {
    rows[i] = (quorumkit_swim_report){i, 0, QUORUMKIT_SWIM_ALIVE};
  }
  rows[64] = (quorumkit_swim_report){UINT64_MAX, 0, QUORUMKIT_SWIM_ALIVE};

  quorumkit_swim* receiver;
  quorumkit_swim_step reply;
  assert(quorumkit_swim_open(&local, 0, rows, 65, &receiver, &reply) == QUORUMKIT_SWIM_OK);
  deliver(receiver, 22, UINT64_MAX, 64, &step);
  assert(step.change_count == 64 && step.packet_count == 1);
  for (size_t i = 0; i < 64; ++i) {
    const quorumkit_swim_view row = step.changes[i];
    assert(row.observer == 64 && row.observed_at == 22 && row.report.subject == i);
    assert(row.report.incarnation == UINT64_MAX - i && row.report.state == QUORUMKIT_SWIM_DEAD);
  }

  deliver(desk, 23, 64, UINT64_MAX, &step);
  assert(step.result && step.result->outcome == QUORUMKIT_SWIM_DIRECT);
  assert(step.result->observer == UINT64_MAX && step.result->boot == UINT64_MAX);
  assert(step.result->incarnation == UINT64_MAX - 64);
  assert(quorumkit_swim_close(receiver) == QUORUMKIT_SWIM_OK);
  assert(quorumkit_swim_close(desk) == QUORUMKIT_SWIM_OK);
}

static void* wrong_thread(void* desk) {
  quorumkit_swim_step step;
  assert(quorumkit_swim_probe(desk, 0, 3, NULL, 0, &step) == QUORUMKIT_SWIM_INVALID);
  assert(quorumkit_swim_close(desk) == QUORUMKIT_SWIM_INVALID);
  return NULL;
}

static void refusals(void) {
  quorumkit_swim* desk = open_desk(1);
  quorumkit_swim_step step = {.incarnation = 17};
  pthread_t thread;
  assert(pthread_create(&thread, NULL, wrong_thread, desk) == 0);
  assert(pthread_join(thread, NULL) == 0);

  quorumkit_swim* invalid = NULL;
  const quorumkit_swim_report duplicate[] = {others[0], others[0]};
  assert(quorumkit_swim_open(&options, 0, duplicate, 2, &invalid, &step) == QUORUMKIT_SWIM_INVALID);
  assert(quorumkit_swim_open(&options, 0, others, SIZE_MAX, &invalid, &step) == QUORUMKIT_SWIM_INVALID);
  assert(quorumkit_swim_open(&options, 0, NULL, 1, &invalid, &step) == QUORUMKIT_SWIM_INVALID);
  assert(!invalid);

  const uint64_t helper = 2;
  const uint8_t byte = 0;
  assert(quorumkit_swim_probe(desk, 0, 3, &helper, SIZE_MAX, &step) == QUORUMKIT_SWIM_INVALID);
  assert(quorumkit_swim_probe(desk, 0, 3, NULL, 1, &step) == QUORUMKIT_SWIM_INVALID);
  assert(quorumkit_swim_probe(desk, 0, 3, NULL, 0, NULL) == QUORUMKIT_SWIM_INVALID);
  assert(quorumkit_swim_receive(desk, 0, 2, &byte, SIZE_MAX, &step) == QUORUMKIT_SWIM_INVALID);
  assert(quorumkit_swim_receive(desk, 0, 2, NULL, 55, &step) == QUORUMKIT_SWIM_INVALID);
  assert(quorumkit_swim_timeout(desk, 0, NULL, &step) == QUORUMKIT_SWIM_INVALID);
  assert(quorumkit_swim_notice(desk, 0, NULL, &step) == QUORUMKIT_SWIM_INVALID);

  const quorumkit_swim_report bad_state = {3, 1, (quorumkit_swim_health)4};
  assert(quorumkit_swim_notice(desk, 0, &bad_state, &step) == QUORUMKIT_SWIM_INVALID);
  assert(step.incarnation == 17);

  const quorumkit_swim_report suspect = {3, 7, QUORUMKIT_SWIM_SUSPECT};
  assert(quorumkit_swim_notice(desk, 9, &suspect, &step) == QUORUMKIT_SWIM_OK);
  assert(quorumkit_swim_probe(desk, 8, 3, NULL, 0, &step) == QUORUMKIT_SWIM_INVALID);
  assert(quorumkit_swim_probe(desk, UINT64_MAX - 9, 3, NULL, 0, &step) == QUORUMKIT_SWIM_EXHAUSTED);
  assert(step.timer_count == 1 && step.timers[0].due == 29 && !step.packet_count);
  assert(step.change_count == 1 && step.changes[0].report.incarnation == 7);

  quorumkit_swim_timer invalid_alarm = step.timers[0];
  invalid_alarm.boot = 7;
  assert(quorumkit_swim_timeout(desk, 29, &invalid_alarm, &step) == QUORUMKIT_SWIM_INVALID);
  assert(quorumkit_swim_timeout(desk, 29, step.timers, &step) == QUORUMKIT_SWIM_OK);
  assert(!step.timer_count && step.change_count == 1 && step.changes[0].report.state == QUORUMKIT_SWIM_DEAD);
  assert(quorumkit_swim_close(desk) == QUORUMKIT_SWIM_OK);
}

int main(void) {
  probe_printer();
  restart_observer();
  full_desk();
  refusals();
  return 0;
}
