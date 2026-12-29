// The front desk sleeps past the probe deadline. When does the printer get its 20 ms to answer?
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "quorumkit/swim.h"

static void check(quorumkit_swim_status status) {
  if (status != QUORUMKIT_SWIM_OK) {
    fprintf(stderr, "SWIM error %d\n", status);
    exit(1);
  }
}

static quorumkit_swim* start(uint64_t node, uint64_t neighbor) {
  const quorumkit_swim_options options = {
      .node = node, .boot = 1, .wait = 3, .period = 10, .grace = 20, .copies = 3, .room = 2};
  const quorumkit_swim_report row = {neighbor, 0, QUORUMKIT_SWIM_ALIVE};

  quorumkit_swim* desk;
  quorumkit_swim_step step;
  check(quorumkit_swim_open(&options, 0, &row, 1, &desk, &step));
  return desk;
}

int main(void) {
  quorumkit_swim* a = start(1, 3);
  quorumkit_swim* c = start(3, 1);
  quorumkit_swim_step step;

  // Drop the first ping. A sleeps through its deadline.
  check(quorumkit_swim_probe(a, 0, 3, NULL, 0, &step));
  check(quorumkit_swim_timeout(a, 36, step.timers, &step));
  printf("A woke %" PRIu64 " ms late\n", step.result->observed_at - step.result->deadline);
  printf("A will check its suspicion at %" PRIu64 " ms\n", step.timers[0].due);

  // The next ping tells C about the suspicion. What comes back?
  check(quorumkit_swim_probe(a, 40, 3, NULL, 0, &step));
  const quorumkit_swim_packet ping = step.packets[0];
  check(quorumkit_swim_receive(c, 41, 1, ping.data, ping.size, &step));

  // C owns the reply bytes. Pass them to A before the next call on C.
  const quorumkit_swim_packet ack = step.packets[0];
  check(quorumkit_swim_receive(a, 42, 3, ack.data, ack.size, &step));

  if (step.change_count) {
    printf("A sees C at incarnation %" PRIu64 "\n", step.changes[0].report.incarnation);
  }
  printf("Timers left at A: %zu\n", step.timer_count);

  check(quorumkit_swim_close(c));
  check(quorumkit_swim_close(a));
  return 0;
}
