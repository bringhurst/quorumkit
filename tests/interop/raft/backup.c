// Lose the first reply and export the first two saved results in C.
#include "quorumkit/raft/backup.h"

#include <inttypes.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "backup_book.h"
#include "quorumkit/raft/seed.h"

static int Seed(const char* root) {
  assert(chdir(root) == 0);
  uint8_t decision[64];
  Ticket("ticket", decision);
  const quorumkit_raft_seed_options request = {
      "restore", "alice", 5, {decision, sizeof(decision)}, "fees-east", "a", "receipts/1", 256 << 20, 1 << 20};
  quorumkit_raft_seed* job = NULL;
  quorumkit_raft_bytes state;
  assert(quorumkit_raft_seed_open(&request, &job, &state) == QUORUMKIT_RAFT_SEED_OK);
  assert(Original(state.data, state.size));
  assert(quorumkit_raft_seed_reopen(job, QUORUMKIT_RAFT_SEED_CREATE, &state) == QUORUMKIT_RAFT_SEED_OK);
  assert(Original(state.data, state.size));

  quorumkit_raft_seed_receipt cut;
  assert(quorumkit_raft_seed_publish(job, &cut) == QUORUMKIT_RAFT_SEED_OK);
  printf("%s %" PRIu64 " %" PRIu64 " %s %" PRIu64 " %" PRIu64 "\n", cut.source.group, cut.source.position.term,
         cut.source.position.index, cut.target.group, cut.target.position.term, cut.target.position.index);
  quorumkit_raft_seed_close(job);
  return 0;
}

static uint64_t Now(void) {
  struct timespec now;
  assert(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
  return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void Next(quorumkit_raft_peer* voter, Book* book) {
  assert(quorumkit_raft_peer_wait(voter, Now(), 50) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_step(voter, Now()) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_effect effect;
  quorumkit_raft_peer_result result;
  Book private_book = {{0}};
  while ((result = quorumkit_raft_peer_next(voter, &effect)) == QUORUMKIT_RAFT_PEER_OK) {
    assert(effect.position.index == 1 && !book->bytes[0]);
    if (effect.kind == QUORUMKIT_RAFT_PREPARE_IMAGE) {
      assert(Original(effect.bytes.data, effect.bytes.size));
      memcpy(private_book.bytes, effect.bytes.data, effect.bytes.size);
      assert(quorumkit_raft_peer_prepared(voter, effect.ticket) == QUORUMKIT_RAFT_PEER_OK);
    } else {
      assert(effect.kind == QUORUMKIT_RAFT_RESTORE && private_book.bytes[0]);
      *book = private_book;
    }
  }
  assert(result == QUORUMKIT_RAFT_PEER_EMPTY);
}

static int Learn(char** args) {
  const quorumkit_raft_peer_options request = {"fees-east", args[2],     args[3], QUORUMKIT_RAFT_JOIN_AS_LEARNER,
                                               {NULL, 0},   "receipts/1"};
  quorumkit_raft_peer* voter;
  assert(quorumkit_raft_peer_open(&request, Now(), &voter) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_effect first;
  assert(quorumkit_raft_peer_next(voter, &first) == QUORUMKIT_RAFT_PEER_EMPTY);
  assert(quorumkit_raft_peer_connect(voter, args[4], 9000) == QUORUMKIT_RAFT_PEER_OK);

  Book book = {{0}};
  quorumkit_raft_peer_view view;
  do {
    Next(voter, &book);
    assert(quorumkit_raft_peer_inspect(voter, &view) == QUORUMKIT_RAFT_PEER_OK);
  } while (view.applied < 6);
  assert(Original(book.bytes, 7));
  printf("Ready %d\n", Charge(&book, 42, 2));
  fflush(stdout);
  while (access(args[5], F_OK) == 0) Next(voter, &book);
  quorumkit_raft_peer_close(voter);
  return 0;
}

static void Submit(quorumkit_raft_peer* peer, uint64_t now, uint64_t term, Book* book, uint8_t id, uint8_t fee) {
  const uint8_t bytes[] = {id, fee};
  const quorumkit_raft_bytes data = {bytes, sizeof(bytes)};
  quorumkit_raft_log_position position;
  assert(quorumkit_raft_peer_submit(peer, now, term, data, &position) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_effect event;
  assert(quorumkit_raft_peer_next(peer, &event) == QUORUMKIT_RAFT_PEER_OK);
  assert(event.kind == QUORUMKIT_RAFT_APPLY && event.bytes.size == 2 && event.position.index == position.index);
  assert(Charge(book, event.bytes.data[0], event.bytes.data[1]) > 0);
  assert(quorumkit_raft_peer_next(peer, &event) == QUORUMKIT_RAFT_PEER_EMPTY);
}

int main(int argc, char** argv) {
  if (argc == 6 && strcmp(argv[1], "learn") == 0) return Learn(argv);
  assert(argc == 3);
  if (strcmp(argv[1], "seed") == 0) return Seed(argv[2]);
  if (strcmp(argv[1], "read") == 0) return ReadBook();
  assert(strcmp(argv[1], "write") == 0 && chdir(argv[2]) == 0);

  const char* names[] = {"a"};
  const quorumkit_raft_peer_options options = {"fees",     "a",         "voter", QUORUMKIT_RAFT_BOOTSTRAP,
                                               {names, 1}, "receipts/1"};
  quorumkit_raft_peer* peer;
  assert(quorumkit_raft_peer_open(&options, 0, &peer) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_peer_view view;
  assert(quorumkit_raft_peer_inspect(peer, &view) == QUORUMKIT_RAFT_PEER_OK);
  const uint64_t now = view.deadline_ms;
  assert(quorumkit_raft_peer_tick(peer, now) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_inspect(peer, &view) == QUORUMKIT_RAFT_PEER_OK);
  Book book = {{0}};
  Submit(peer, now, view.term, &book, 41, 7);
  Submit(peer, now, view.term, &book, 42, 2);
  const quorumkit_raft_bytes state = {book.bytes, 7};
  assert(quorumkit_raft_peer_snapshot(peer, now, state) == QUORUMKIT_RAFT_PEER_OK);

  const quorumkit_raft_export_options request = {"queue", "registry-2026",   "morning",       "fees", "receipts/1",
                                                 3,       256 * 1024 * 1024, 64 * 1024 * 1024};
  quorumkit_raft_export* job;
  assert(quorumkit_raft_export_reserve(&request, &job) == QUORUMKIT_RAFT_EXPORT_OK);
  quorumkit_raft_log_position cut;
  assert(quorumkit_raft_peer_pin(peer, job, &cut) == QUORUMKIT_RAFT_EXPORT_OK && cut.index == 3);
  quorumkit_raft_peer_close(peer);
  assert(quorumkit_raft_export_finish(job) == QUORUMKIT_RAFT_EXPORT_OK);
  quorumkit_raft_export_close(job);
}
