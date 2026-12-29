#include "quorumkit/abd/simulation.h"

#include <assert.h>
#include <string.h>

// Only A has Steve. If Bob reads through A and B and A loses power,
// what will Carol see through B and C? Expect Steve both times.
typedef quorumkit_abd_simulation Simulation;
typedef quorumkit_abd_sim_call Call;
typedef quorumkit_abd_sim_result Result;
typedef quorumkit_abd_bytes Bytes;

static const Bytes kGale = {(const uint8_t*)"Gale", 4};
static const Bytes kSteve = {(const uint8_t*)"Steve", 5};
static const Bytes kShirley = {(const uint8_t*)"Shirley", 7};

static Result Wait(Simulation* boards, Call call) {
  Result answer;
  assert(quorumkit_abd_sim_wait(boards, call, 100, &answer) == QUORUMKIT_ABD_OK);
  return answer;
}

static quorumkit_abd_tag Read(Simulation* boards, uint64_t peer, Bytes expected) {
  Call call;
  assert(quorumkit_abd_sim_begin_read(boards, peer, &call) == QUORUMKIT_ABD_OK);
  const Result answer = Wait(boards, call);
  assert(answer.kind == QUORUMKIT_ABD_READ && answer.value.size == expected.size);
  assert(!expected.size || memcmp(answer.value.data, expected.data, expected.size) == 0);
  return answer.tag;
}

static void InterruptedWrite(uint64_t seed) {
  Simulation* boards;
  assert(quorumkit_abd_sim_open(3, 0, kGale, seed, &boards) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_crash(boards, 1) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_crash(boards, 2) == QUORUMKIT_ABD_OK);

  Call update;
  assert(quorumkit_abd_sim_begin_write(boards, 0, kSteve, &update) == QUORUMKIT_ABD_OK);
  Result missing = {0};
  assert(quorumkit_abd_sim_wait(boards, update, 100, &missing) == QUORUMKIT_ABD_INCOMPLETE);
  assert(missing.kind == QUORUMKIT_ABD_NO_RESULT);
  assert(quorumkit_abd_sim_begin_write(boards, 0, kShirley, &update) == QUORUMKIT_ABD_BUSY);

  assert(quorumkit_abd_sim_crash(boards, 0) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_restart(boards, 0) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_wait(boards, update, 100, &missing) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_restart(boards, 1) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_begin_write(boards, 1, kShirley, &update) == QUORUMKIT_ABD_NOT_WRITER);
  assert(Read(boards, 1, kSteve).counter == 1);

  assert(quorumkit_abd_sim_crash(boards, 0) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_restart(boards, 2) == QUORUMKIT_ABD_OK);
  assert(Read(boards, 2, kSteve).counter == 1);
  quorumkit_abd_sim_close(boards);
}

// Neither writer has heard from a neighbor yet. Will they reserve the
// same counter? Both writes can finish. Compare the tags on the receipts
// before predicting what Carol reads.
static uint64_t Race(uint64_t seed) {
  Simulation* boards;
  assert(quorumkit_abd_sim_open(3, QUORUMKIT_ABD_ALL_WRITERS, kGale, seed, &boards) == QUORUMKIT_ABD_OK);

  Call alice, bob;
  assert(quorumkit_abd_sim_begin_write(boards, 0, kSteve, &alice) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_begin_write(boards, 1, kShirley, &bob) == QUORUMKIT_ABD_OK);
  const Result a = Wait(boards, alice);
  const Result b = Wait(boards, bob);
  assert(a.kind == QUORUMKIT_ABD_WRITTEN && b.kind == QUORUMKIT_ABD_WRITTEN);
  assert(a.tag.writer == 0 && b.tag.writer == 1);

  const bool first = a.tag.counter > b.tag.counter;
  const quorumkit_abd_tag winner = first ? a.tag : b.tag;
  const quorumkit_abd_tag answer = Read(boards, 2, first ? kSteve : kShirley);
  assert(answer.writer == winner.writer && answer.counter == winner.counter);

  assert(quorumkit_abd_sim_crash(boards, 0) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_crash(boards, 1) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_restart(boards, 1) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_restart(boards, 0) == QUORUMKIT_ABD_OK);

  Call next;
  assert(quorumkit_abd_sim_begin_write(boards, 0, (Bytes){0}, &next) == QUORUMKIT_ABD_OK);
  assert(next.request.sequence == alice.request.sequence + 1);
  assert(Wait(boards, next).tag.counter > winner.counter);
  Read(boards, 1, (Bytes){0});
  quorumkit_abd_sim_close(boards);
  return 10 * a.tag.counter + b.tag.counter;
}

static void Retry(void) {
  Simulation* boards;
  assert(quorumkit_abd_sim_open(3, 0, kGale, 42, &boards) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_crash(boards, 1) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_crash(boards, 2) == QUORUMKIT_ABD_OK);

  Call update;
  assert(quorumkit_abd_sim_begin_write(boards, 0, kSteve, &update) == QUORUMKIT_ABD_OK);
  Result answer = {0};
  assert(quorumkit_abd_sim_wait(boards, update, 100, &answer) == QUORUMKIT_ABD_INCOMPLETE);
  assert(quorumkit_abd_sim_restart(boards, 1) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_wait(boards, update, 1, &answer) == QUORUMKIT_ABD_INCOMPLETE);
  assert(Wait(boards, update).tag.counter == 1);

  // The old read's packets survive B's crash. A restart loses the
  // caller. Only the new request can take an answer home.
  Call old, current;
  assert(quorumkit_abd_sim_begin_read(boards, 1, &old) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_wait(boards, old, 1, &answer) == QUORUMKIT_ABD_INCOMPLETE);
  assert(quorumkit_abd_sim_crash(boards, 1) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_restart(boards, 1) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_begin_read(boards, 1, &current) == QUORUMKIT_ABD_OK);
  assert(current.request.sequence == old.request.sequence + 1);
  assert(quorumkit_abd_sim_wait(boards, old, 100, &answer) == QUORUMKIT_ABD_INVALID);
  assert(Wait(boards, current).tag.counter == 1);

  Read(boards, 0, kSteve);
  assert(quorumkit_abd_sim_wait(boards, update, 100, &answer) == QUORUMKIT_ABD_INVALID);
  quorumkit_abd_sim_close(boards);
}

static void LostMajority(void) {
  Simulation* boards;
  assert(quorumkit_abd_sim_open(4, 3, kGale, 42, &boards) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_crash(boards, 0) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_crash(boards, 1) == QUORUMKIT_ABD_OK);

  Call call;
  Result answer = {0};
  assert(quorumkit_abd_sim_begin_read(boards, 2, &call) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_wait(boards, call, 100, &answer) == QUORUMKIT_ABD_INCOMPLETE);
  assert(quorumkit_abd_sim_restart(boards, 1) == QUORUMKIT_ABD_OK);
  assert(Wait(boards, call).tag.counter == 0);
  quorumkit_abd_sim_close(boards);
}

static void LastWriter(void) {
  Simulation* boards;
  assert(quorumkit_abd_sim_open(64, 63, kGale, 1, &boards) == QUORUMKIT_ABD_OK);
  Call call;
  uint8_t binary[QUORUMKIT_ABD_MAX_VALUE] = {0, 255};
  const Bytes value = {binary, sizeof(binary)};
  assert(quorumkit_abd_sim_begin_write(boards, 63, value, &call) == QUORUMKIT_ABD_OK);
  binary[1] = 0;
  assert(Wait(boards, call).tag.writer == 63);

  binary[1] = 255;
  assert(Read(boards, 0, value).writer == 63);
  quorumkit_abd_sim_close(boards);
}

static void SeparateGroups(void) {
  Simulation *a, *b;
  const Bytes bad = {NULL, 1};
  const Bytes large = {kGale.data, QUORUMKIT_ABD_MAX_VALUE + 1};
  assert(quorumkit_abd_sim_open(0, 0, kGale, 0, &a) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_open(65, 0, kGale, 0, &a) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_open(1, 1, kGale, 0, &a) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_open(1, 0, bad, 0, &a) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_open(1, 0, large, 0, &a) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_open(1, 0, kGale, 0, NULL) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_open(1, 0, kGale, 0, &a) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_open(1, 0, (Bytes){0}, 0, &b) == QUORUMKIT_ABD_OK);

  Call local = {0}, other;
  assert(quorumkit_abd_sim_begin_read(NULL, 0, &local) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_begin_read(a, 1, &local) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_begin_read(a, 0, NULL) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_begin_write(a, 0, large, &local) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_begin_write(a, 0, bad, &local) == QUORUMKIT_ABD_INVALID);
  assert(!local.group);

  assert(quorumkit_abd_sim_begin_read(a, 0, &local) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_begin_read(b, 0, &other) == QUORUMKIT_ABD_OK);
  assert(local.group != other.group && local.request.sequence == other.request.sequence);
  Result answer = {0};
  assert(quorumkit_abd_sim_wait(a, other, 1, &answer) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_wait(a, local, 0, &answer) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_wait(a, local, 60001, &answer) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_wait(a, local, 1, NULL) == QUORUMKIT_ABD_INVALID);
  assert(answer.kind == QUORUMKIT_ABD_NO_RESULT);
  assert(quorumkit_abd_sim_wait(a, local, 1, &answer) == QUORUMKIT_ABD_OK);
  assert(answer.kind == QUORUMKIT_ABD_READ && answer.value.size == 4);

  assert(quorumkit_abd_sim_restart(a, 0) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_crash(a, 0) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_sim_crash(a, 0) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_sim_begin_read(a, 0, &local) == QUORUMKIT_ABD_INVALID);
  quorumkit_abd_sim_close(a);

  assert(Wait(b, other).value.size == 0);
  quorumkit_abd_sim_close(b);
  quorumkit_abd_sim_close(NULL);
}

int main(void) {
  bool tie = false;
  bool later = false;
  for (uint64_t seed = 0; seed < 32; ++seed) {
    InterruptedWrite(seed);
    const uint64_t counters = Race(seed);
    assert(Race(seed) == counters);
    tie = tie || counters == 11;
    later = later || counters == 12 || counters == 21;
  }
  assert(tie && later);

  Retry();
  LostMajority();
  LastWriter();
  SeparateGroups();
}
