#include <assert.h>
#include <string.h>

#include "quorumkit/abd.h"

// Alice leaves Steve at door C. Bob asks B and C. Which door has the
// name he must copy? Can he go home if B has already moved on?
static const quorumkit_abd_configuration group = {3, 2, 2};
static const quorumkit_abd_request bob = {1, 1};
static const quorumkit_abd_tag gale = {0, 0};

static void ReadSign(void) {
  quorumkit_abd_tag steve;
  assert(quorumkit_abd_successor(group, 0, 0, gale, &steve) == QUORUMKIT_ABD_OK);
  assert(steve.counter == 1 && steve.writer == 0);

  const char* names[] = {"Gale", "Gale", "Steve"};
  const quorumkit_abd_report reports[] = {{1, bob, gale}, {2, bob, steve}};
  quorumkit_abd_peer source = 9;
  assert(quorumkit_abd_select(group, bob, reports, 1, &source) == QUORUMKIT_ABD_INCOMPLETE);
  assert(source == 9);
  assert(quorumkit_abd_select(group, bob, reports, 2, &source) == QUORUMKIT_ABD_OK);
  assert(source == 2 && strcmp(names[source], "Steve") == 0);

  bool replace = false;
  assert(quorumkit_abd_install(group, gale, steve, false, &replace) == QUORUMKIT_ABD_OK && replace);
  assert(quorumkit_abd_install(group, steve, steve, false, &replace) == QUORUMKIT_ABD_CONFLICT && replace);
  assert(quorumkit_abd_install(group, steve, steve, true, &replace) == QUORUMKIT_ABD_OK && !replace);

  const quorumkit_abd_tag shirley = {2, 0};
  assert(quorumkit_abd_install(group, shirley, steve, false, &replace) == QUORUMKIT_ABD_OK && !replace);
  quorumkit_abd_ack acks[] = {{2, bob, steve, steve}, {1, bob, steve, shirley}};
  assert(quorumkit_abd_acknowledged(group, bob, steve, acks, 1) == QUORUMKIT_ABD_INCOMPLETE);
  assert(quorumkit_abd_acknowledged(group, bob, steve, acks, 2) == QUORUMKIT_ABD_OK);

  acks[1].saved = gale;
  assert(quorumkit_abd_acknowledged(group, bob, steve, acks, 2) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_acknowledged(group, bob, steve, &acks[1], 1) == QUORUMKIT_ABD_INVALID);
}

static void Limits(void) {
  assert(!quorumkit_abd_valid((quorumkit_abd_configuration){0, 0, 0}));
  assert(!quorumkit_abd_valid((quorumkit_abd_configuration){65, 33, 33}));
  assert(!quorumkit_abd_valid((quorumkit_abd_configuration){3, UINT64_MAX, 1}));
  for (uint64_t queries = 0; queries <= 5; ++queries) {
    for (uint64_t copies = 0; copies <= 5; ++copies) {
      const quorumkit_abd_configuration group = {5, queries, copies};
      assert(quorumkit_abd_valid(group) == (queries + copies > 5));
    }
  }

  const quorumkit_abd_configuration all = {64, 64, 1};
  const quorumkit_abd_request request = {63, INT64_MAX};
  quorumkit_abd_report reports[64];
  for (unsigned i = 0; i < 64; ++i) {
    reports[i] = (quorumkit_abd_report){i, request, {1, i}};
  }
  quorumkit_abd_peer source;
  assert(quorumkit_abd_select(all, request, reports, 64, &source) == QUORUMKIT_ABD_OK && source == 63);
  const quorumkit_abd_ack ack = {63, request, gale, {1, 63}};
  assert(quorumkit_abd_acknowledged(all, request, gale, &ack, 1) == QUORUMKIT_ABD_OK);

  quorumkit_abd_tag next;
  assert(quorumkit_abd_successor(all, 63, INT64_MAX - 1, gale, &next) == QUORUMKIT_ABD_OK);
  assert(next.counter == INT64_MAX && next.writer == 63);
  assert(quorumkit_abd_successor(all, 1, 0, next, &next) == QUORUMKIT_ABD_EXHAUSTED);
  assert(quorumkit_abd_successor(all, 1, INT64_MAX, gale, &next) == QUORUMKIT_ABD_EXHAUSTED);
  assert(next.counter == INT64_MAX && next.writer == 63);
  assert(quorumkit_abd_successor(all, 2, 0, ack.saved, &next) == QUORUMKIT_ABD_OK);
  assert(next.counter == 2 && next.writer == 2);
}

static void BadInputs(void) {
  const quorumkit_abd_tag impossible = {0, 1};
  const quorumkit_abd_request old = {1, 0};
  quorumkit_abd_tag next = gale;
  bool replace = true;
  assert(quorumkit_abd_install(group, impossible, gale, true, &replace) == QUORUMKIT_ABD_INVALID && replace);
  assert(quorumkit_abd_install(group, gale, gale, true, NULL) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_successor(group, 3, 1, gale, &next) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_successor(group, 1, UINT64_MAX, gale, &next) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_successor(group, 1, 1, impossible, &next) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_successor(group, 1, 1, gale, NULL) == QUORUMKIT_ABD_INVALID);

  quorumkit_abd_peer source = 4;
  quorumkit_abd_report answers[] = {{1, bob, gale}, {1, bob, gale}};
  assert(quorumkit_abd_select(group, bob, NULL, 0, &source) == QUORUMKIT_ABD_INCOMPLETE);
  assert(quorumkit_abd_select(group, bob, NULL, 1, &source) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_select(group, bob, answers, 2, NULL) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_select(group, bob, answers, SIZE_MAX, &source) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_select(group, bob, answers, 2, &source) == QUORUMKIT_ABD_INVALID);
  answers[1].peer = 3;
  assert(quorumkit_abd_select(group, bob, answers, 2, &source) == QUORUMKIT_ABD_INVALID);
  answers[1].peer = 2;
  answers[1].request.sequence++;
  assert(quorumkit_abd_select(group, bob, answers, 2, &source) == QUORUMKIT_ABD_INVALID);
  answers[1] = (quorumkit_abd_report){2, bob, {UINT64_MAX, 0}};
  assert(quorumkit_abd_select(group, bob, answers, 2, &source) == QUORUMKIT_ABD_INVALID);
  assert(source == 4);

  quorumkit_abd_ack acks[] = {{0, bob, gale, gale}, {0, bob, gale, gale}};
  assert(quorumkit_abd_acknowledged(group, bob, gale, NULL, 0) == QUORUMKIT_ABD_INCOMPLETE);
  assert(quorumkit_abd_acknowledged(group, bob, gale, NULL, 2) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_acknowledged(group, bob, gale, acks, SIZE_MAX) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_acknowledged(group, bob, gale, acks, 2) == QUORUMKIT_ABD_INVALID);
  acks[1].peer = 2;
  assert(quorumkit_abd_acknowledged(group, old, gale, acks, 2) == QUORUMKIT_ABD_INVALID);
  acks[1].request.owner = 0;
  assert(quorumkit_abd_acknowledged(group, bob, gale, acks, 2) == QUORUMKIT_ABD_INVALID);
  acks[1] = (quorumkit_abd_ack){2, bob, {1, 1}, {1, 1}};
  assert(quorumkit_abd_acknowledged(group, bob, gale, acks, 2) == QUORUMKIT_ABD_INVALID);
}

// With five doors it takes three answers. Should Bob wait for C
// if A and B answered different requests? Try both trips.
static void ShortBatches(void) {
  const quorumkit_abd_configuration five = {5, 3, 3};
  quorumkit_abd_report reports[] = {{0, bob, gale}, {1, bob, gale}};
  quorumkit_abd_ack acks[] = {{0, bob, gale, gale}, {1, bob, gale, gale}};
  quorumkit_abd_peer source = 9;

  assert(quorumkit_abd_select(five, bob, reports, 2, &source) == QUORUMKIT_ABD_INCOMPLETE);
  assert(quorumkit_abd_acknowledged(five, bob, gale, acks, 2) == QUORUMKIT_ABD_INCOMPLETE);

  reports[1].request.owner = 0;
  acks[1].request.sequence = 2;
  assert(quorumkit_abd_select(five, bob, reports, 2, &source) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_acknowledged(five, bob, gale, acks, 2) == QUORUMKIT_ABD_INVALID);

  reports[1] = reports[0];
  acks[1] = acks[0];
  assert(quorumkit_abd_select(five, bob, reports, 2, &source) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_acknowledged(five, bob, gale, acks, 2) == QUORUMKIT_ABD_INVALID);

  reports[1].peer = UINT64_MAX;
  acks[1].peer = UINT64_MAX;
  assert(quorumkit_abd_select(five, bob, reports, 2, &source) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_acknowledged(five, bob, gale, acks, 2) == QUORUMKIT_ABD_INVALID);
  assert(source == 9);
}

int main(void) {
  ReadSign();
  ShortBatches();
  Limits();
  BadInputs();
}
